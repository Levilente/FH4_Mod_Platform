// FH4 Mod Platform: dinput8.dll proxy + mod loader + documented API.
// Never patch game code bytes (integrity protection crashes FH4);
// hooks are vtable / descriptor / data writes only. Every risky step
// logs before and after so platform.log names the failing step.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <cstdint>
#include <string>
#include <vector>
#include <algorithm>
#include <map>
#include <xinput.h>
#include <winhttp.h>
#include <shellapi.h>
#include <cstdlib>
#include <clocale>
#include <cmath>
#include "dualsense_platform.h"

static HMODULE g_real = nullptr;
static std::wstring g_dir;
extern "C" int FH4PlatformPadGetState(void*); static void install_telemetry_hook(); static DWORD WINAPI mediapc_thread(LPVOID); static DWORD WINAPI unit_desc_thread(LPVOID); static DWORD WINAPI unit_table_thread(LPVOID); static DWORD WINAPI early_bind_thread(LPVOID); static DWORD WINAPI own_register_thread(LPVOID); static DWORD WINAPI mgr_hook_thread(LPVOID); static void hot_reload(); static void ensure_dir(const std::wstring& p);
struct LoadedMod{std::wstring dll; HMODULE handle;}; static std::vector<LoadedMod> g_loaded;
extern "C" __declspec(dllexport) void FH4PlatformSaveSnapshot(); extern "C" __declspec(dllexport) void FH4PlatformCheckUpdates();
extern "C" __declspec(dllexport) const char* FH4PlatformVersion();
extern "C" __declspec(dllexport) void* FH4PlatformShowConfirmPopup(void* page,const wchar_t* title,const wchar_t* msg,int yes_id,int no_id,void* record);
extern "C" __declspec(dllexport) int FH4PlatformRunCommand(const char* name);
extern "C" __declspec(dllexport) void FH4PlatformWriteMediapc(const char* rel_path,const void* data,unsigned len);

static void first_call_log(int idx, const char* what, DWORD result) {
    static volatile long seen[16] = {};
    if (InterlockedExchange(&seen[idx], 1)) return;
    std::wstring p = g_dir + L"\\fh4-mods\\platform.log";
    FILE* f = _wfopen(p.c_str(), L"a");
    if (f) { fprintf(f, "xinput call: %s -> %lu\n", what, result); fclose(f); }
}
static FARPROC real_proc(const char* name) {
    if (!g_real) {
        wchar_t path[MAX_PATH];
        GetSystemDirectoryW(path, MAX_PATH);
        wcscat_s(path, L"\\xinput1_3.dll");
        g_real = LoadLibraryW(path);
    }
    return g_real ? GetProcAddress(g_real, name) : nullptr;
}
static FARPROC real_ord(int ord) {
    if (!g_real) real_proc("XInputGetState");
    return g_real ? GetProcAddress(g_real, MAKEINTRESOURCEA(ord)) : nullptr;
}

extern "C" {
__declspec(dllexport) HRESULT WINAPI DirectInput8Create(HINSTANCE h, DWORD v, const GUID* g, void** o, void* u) {
    static auto fn = (HRESULT(WINAPI*)(HINSTANCE,DWORD,const GUID*,void**,void*))nullptr;
    if (!fn) {
        wchar_t path[MAX_PATH]; GetSystemDirectoryW(path, MAX_PATH);
        wcscat_s(path, L"\\dinput8.dll");
        HMODULE m = LoadLibraryW(path);
        fn = m ? (decltype(fn))GetProcAddress(m, "DirectInput8Create") : nullptr;
    }
    return fn ? fn(h, v, g, o, u) : E_FAIL;
}
__declspec(dllexport) HRESULT WINAPI DllCanUnloadNow() { return S_FALSE; }
__declspec(dllexport) HRESULT WINAPI DllGetClassObject(const GUID*, const GUID*, void**) { return E_FAIL; }
__declspec(dllexport) HRESULT WINAPI DllRegisterServer() { return E_FAIL; }
__declspec(dllexport) HRESULT WINAPI DllUnregisterServer() { return E_FAIL; }
} // extern "C"

static void log_pe(FILE* log, const std::wstring& exe) {
    FILE* f = _wfopen(exe.c_str(), L"rb");
    if (!f) { fprintf(log, "exe: cannot open for reading\n"); return; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fprintf(log, "exe size: %ld bytes\n", size);
    std::vector<unsigned char> head(0x1000);
    fseek(f, 0, SEEK_SET);
    size_t got = fread(head.data(), 1, head.size(), f);
    if (got < 0x40 || head[0] != 'M' || head[1] != 'Z') { fprintf(log, "exe: no MZ header\n"); fclose(f); return; }
    DWORD pe_off = *(DWORD*)(head.data() + 0x3C);
    if (pe_off + 0x108 > got) { // header beyond first page: read it directly
        head.resize(pe_off + 0x108);
        fseek(f, 0, SEEK_SET);
        got = fread(head.data(), 1, head.size(), f);
    }
    if (memcmp(head.data() + pe_off, "PE\0\0", 4) != 0) { fprintf(log, "exe: no PE signature\n"); fclose(f); return; }
    const unsigned char* coff = head.data() + pe_off + 4;
    WORD nsec = *(WORD*)(coff + 2);
    DWORD stamp = *(DWORD*)(coff + 4);
    WORD opt_size = *(WORD*)(coff + 16);
    const unsigned char* opt = coff + 20;
    DWORD size_image = *(DWORD*)(opt + 56);
    DWORD entry = *(DWORD*)(opt + 16);
    fprintf(log, "pe timestamp: 0x%08lX\n", stamp);
    fprintf(log, "pe SizeOfImage: 0x%08lX\n", size_image);
    fprintf(log, "pe entry RVA: 0x%08lX\n", entry);
    struct Sec { char name[9]; DWORD va, vsize, raw, rawsize; };
    std::vector<Sec> secs;
    const unsigned char* secp = opt + opt_size;
    for (int i = 0; i < nsec; i++, secp += 40) {
        Sec s{}; memcpy(s.name, secp, 8); s.name[8] = 0;
        s.vsize = *(DWORD*)(secp + 8); s.va = *(DWORD*)(secp + 12);
        s.rawsize = *(DWORD*)(secp + 16); s.raw = *(DWORD*)(secp + 20);
        secs.push_back(s);
        fprintf(log, "section %-8s va=0x%08lX vsize=0x%08lX raw=0x%08lX rawsize=0x%08lX\n",
                s.name, s.va, s.vsize, s.raw, s.rawsize);
    }
    auto rva2off = [&](DWORD rva) -> long {
        for (auto& s : secs) if (rva >= s.va && rva < s.va + s.vsize) return (long)(s.raw + (rva - s.va));
        return -1;
    };
    // Import directory is data directory entry 1 (PE32+ optional header).
    DWORD imp_rva = *(DWORD*)(opt + 112 + 8);
    fprintf(log, "imports:\n");
    if (imp_rva) {
        long off = rva2off(imp_rva);
        for (int i = 0; i < 128 && off >= 0; i++, off += 20) {
            unsigned char desc[20];
            fseek(f, off, SEEK_SET);
            if (fread(desc, 1, 20, f) != 20) break;
            DWORD name_rva = *(DWORD*)(desc + 12);
            if (!name_rva) break;
            long noff = rva2off(name_rva);
            char name[128] = {};
            if (noff >= 0) { fseek(f, noff, SEEK_SET); fread(name, 1, sizeof(name) - 1, f); }
            fprintf(log, "  %s\n", name);
        }
    }
    fclose(f);
}


// ---- Platform services (0.5.0) ----
// Known FH4 build: Steam final lineage, PE timestamp + SizeOfImage.
static bool exe_known(FILE* log) {
    unsigned char* base = (unsigned char*)GetModuleHandleW(nullptr);
    DWORD pe = *(DWORD*)(base + 0x3C);
    DWORD stamp = *(DWORD*)(base + pe + 8);
    DWORD size_image = *(DWORD*)(base + pe + 24 + 56);
    bool ok = (stamp == 0x655E0821 && size_image == 0x09B10E00);
    fprintf(log, "exe check: stamp=0x%08lX size_image=0x%08lX -> %s\n",
            stamp, size_image, ok ? "KNOWN BUILD" : "UNKNOWN BUILD, mods disabled");
    return ok;
}
// mods.ini: [mods] section, name=1/0, file order = load order.
static std::vector<std::pair<std::wstring,int>> read_mods_ini(const std::wstring& mods) {
    std::vector<std::pair<std::wstring,int>> out;
    FILE* f = _wfopen((mods + L"\\mods.ini").c_str(), L"r");
    if (!f) return out;
    char line[512]; bool in_mods = false;
    while (fgets(line, sizeof(line), f)) {
        std::string t = line;
        t.erase(std::remove_if(t.begin(), t.end(), [](char c){return c=='\r'||c=='\n'||c==' '||c=='\t';}), t.end());
        if (t.empty() || t[0]==';' || t[0]=='#') continue;
        if (t[0]=='[') { in_mods = (t == "[mods]"); continue; }
        if (!in_mods) continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string name = t.substr(0, eq);
        int en = atoi(t.substr(eq+1).c_str());
        out.push_back({std::wstring(name.begin(), name.end()), en});
    }
    fclose(f);
    return out;
}
// add_sql service: queue SQL, run on CDatabase exec (game thread).
typedef uint64_t (*ExecFn)(void*, void*, void*, void*);
static ExecFn g_orig_exec = nullptr;
static std::vector<std::string> g_sql_queue;
static CRITICAL_SECTION g_sql_lock;
static std::wstring g_mods_dir;
static CRITICAL_SECTION g_log_lock; static volatile LONG g_log_lock_ready=0;
// 5.1.5: mclg (modscommand.log) gets the same lock pattern as plat_log;
// both locks are initialized in DllMain before any thread spawns, so
// the lazy-init race in plat_log can never be reached concurrently.
static CRITICAL_SECTION g_mclg_lock; static volatile LONG g_mclg_lock_ready=0;
// 5.1.5: modscommand enabled captured once at startup (DllMain, after
// mods.ini ensure/merge). The handler gates on this, not the live ini,
// so toggling modscommand off on the page cannot lock the page out
// before the restart that applies it. -1 = not captured yet.
static volatile LONG g_modscommand_enabled=-1;
static char g_stage[256]="boot"; static char g_stage_mod[64]="platform";
static volatile ULONGLONG g_stage_tick=0; static volatile LONG g_stage_seq=0;
static void vplat_log(const char* fmt, va_list ap) {
    // 5.2.6 lag fix: persistent handle. 5.2.5 opened/flushed/closed
    // platform.log on EVERY line; slot437 telemetry logged 42,302
    // lines in one driving session on the physics thread = the lag.
    if(g_mods_dir.empty()) return;
    if(InterlockedCompareExchange(&g_log_lock_ready,1,0)==0) InitializeCriticalSection(&g_log_lock);
    EnterCriticalSection(&g_log_lock);
    static FILE* f=nullptr;
    if(!f) f=_wfopen((g_mods_dir + L"\\platform.log").c_str(), L"a");
    if (f) { SYSTEMTIME st; GetLocalTime(&st);
      fprintf(f,"[%02d:%02d:%02d.%03d] ",st.wHour,st.wMinute,st.wSecond,st.wMilliseconds);
      vfprintf(f, fmt, ap);
      fflush(f); }
    LeaveCriticalSection(&g_log_lock);
}
static void plat_log(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); vplat_log(fmt, ap); va_end(ap);
}
static void set_stage(const char* mod,const char* stage){
    _snprintf(g_stage_mod,sizeof g_stage_mod,"%s",mod?mod:"platform");
    _snprintf(g_stage,sizeof g_stage,"%s",stage?stage:"?");
    g_stage_tick=GetTickCount64(); InterlockedIncrement(&g_stage_seq);
    plat_log("STAGE [%s] %s\n",g_stage_mod,g_stage);
}
struct HookRec{std::string kind; unsigned long long target; void* fn;};
static std::vector<HookRec> g_hook_registry;
static void register_hook(const char* kind,unsigned long long target,void* fn){
 for(auto&h:g_hook_registry) if(h.kind==kind&&h.target==target&&h.fn!=fn)
   plat_log("hook CONFLICT %s target=0x%llX existing fn=%p new fn=%p (last writer wins)\n",
     kind,target,h.fn,fn);
 g_hook_registry.push_back({kind,target,fn});
 plat_log("hook registered %s target=0x%llX fn=%p total=%d\n",kind,target,fn,(int)g_hook_registry.size()); }
extern "C" __declspec(dllexport) void FH4PlatformStage(const char* mod,const char* stage){ set_stage(mod,stage); }
// DualSense TU logging/stage (dualsense_platform.h): same platform.log,
// same lock, so lines interleave correctly with the rest of the platform.
FH4_DS_INTERNAL void fh4_ds_log(const char* fmt, ...){
    va_list ap; va_start(ap, fmt); vplat_log(fmt, ap); va_end(ap); }
FH4_DS_INTERNAL void fh4_ds_stage(const char* stage){
    // Log marker only: never overwrite the loader stage the stall
    // watchdog watches (a DualSense connect mid-load must not mask it).
    plat_log("STAGE [dualsense] %s\n",stage); }
static volatile LONG64 g_exec_count=0;
static DWORD WINAPI heartbeat_thread(LPVOID){
    ULONGLONG start=GetTickCount64(); LONG last_seq=-1; int stall_warned=0;
    for(;;){ Sleep(2000); ULONGLONG now=GetTickCount64();
      ULONGLONG age=g_stage_tick?now-g_stage_tick:0;
      static LONG64 last_exec=0; LONG64 ec=g_exec_count; plat_log("HEARTBEAT t=%llus stage=[%s] %s age=%llums seq=%ld db_exec_2s=%lld db_exec_total=%lld\n",
        (unsigned long long)((now-start)/1000),g_stage_mod,g_stage,
        (unsigned long long)age,(long)g_stage_seq,(long long)(ec-last_exec),(long long)ec); last_exec=ec;
      bool idle=strstr(g_stage,"idle")||strstr(g_stage,"init-end")||strstr(g_stage,"platform-ok");
      if(age>10000 && !idle && !stall_warned){ stall_warned=1;
        plat_log("STALL: no progress >10s, last stage=[%s] %s age=%llums -- this mod/stage is the fault\n",
          g_stage_mod,g_stage,(unsigned long long)age); }
      if(g_stage_seq!=last_seq){ last_seq=g_stage_seq; stall_warned=0; }
    }
}
// 5.1.8: case-insensitive substring for exec SQL classification.
static bool sql_contains(const char* sql,const char* needle){
 if(!sql||!needle||!*needle)return false;
 size_t nl=strlen(needle);
 for(const char* p=sql;*p;p++){
   size_t i=0;
   while(i<nl&&p[i]&&tolower((unsigned char)p[i])==tolower((unsigned char)needle[i]))i++;
   if(i==nl)return true; }
 return false; }
// 5.1.8 spacer ID remap, deferred: the profile DB is not attached
// when the startup SQL batch drains, so old huge spacer PartIds
// (front 800M+CarBodyId*40+level, rear 850M+...) in the fitted
// garage columns and owned-parts rows are remapped to the new
// small IDs (fitmentplus.cpp) on the first game SQL that touches
// Career_Garage -- proof the profile is attached -- before that
// statement itself runs, so the game reads remapped IDs. Simple
// individual UPDATEs only (complex statements no-op in game exec).
// Inverse: level=old%40, CarBodyId=(old-base)/40 (integer div).
static volatile LONG g_spacer_remap_done=0;
static void spacer_id_remap(void* self,const char* trigger_sql){
 if(InterlockedCompareExchange(&g_spacer_remap_done,1,0)!=0)return;
 plat_log("spacer remap: first Career_Garage SQL, profile attached, remapping old huge spacer IDs before it runs: %.300s\n",
   trigger_sql?trigger_sql:"(null)");
 static unsigned char buf[65536];
 const char* stmts[]={
  "UPDATE Profile0_Career_Garage SET TrackSpacingFront=6000000+((((TrackSpacingFront-800000000)/40)/1000)*10+(((TrackSpacingFront-800000000)/40)%1000))*40+(TrackSpacingFront%40) WHERE TrackSpacingFront BETWEEN 800000000 AND 999999999",
  "UPDATE Profile0_Career_Garage SET TrackSpacingRear=8000000+((((TrackSpacingRear-850000000)/40)/1000)*10+(((TrackSpacingRear-850000000)/40)%1000))*40+(TrackSpacingRear%40) WHERE TrackSpacingRear BETWEEN 850000000 AND 999999999",
  "UPDATE Profile0_Career_PurchasedParts SET PartId=6000000+((((PartId-800000000)/40)/1000)*10+(((PartId-800000000)/40)%1000))*40+(PartId%40) WHERE PartEnum=42 AND PartId BETWEEN 800000000 AND 999999999",
  "UPDATE Profile0_Career_PurchasedParts SET PartId=8000000+((((PartId-850000000)/40)/1000)*10+(((PartId-850000000)/40)%1000))*40+(PartId%40) WHERE PartEnum=43 AND PartId BETWEEN 850000000 AND 999999999",
 };
 for(int i=0;i<4;i++){ ULONGLONG s0=GetTickCount64();
   memset(buf,0,sizeof(buf));
   uint64_t r=g_orig_exec(self,buf,(void*)stmts[i],nullptr);
   plat_log("spacer remap SQL %d/4 %llums -> %llu : %s\n",i+1,
     (unsigned long long)(GetTickCount64()-s0),(unsigned long long)r,stmts[i]); }
 plat_log("spacer remap done (fitted TrackSpacingFront/Rear + owned PartEnum 42/43)\n"); }
// ---- 5.1.9 upgrade bridge: NEW upgrade slots/types (FH3-style) ----
// Audit (docs/upgrade-bridge.md): FH4 descriptor array 0x7432570
// clamps enum to 44, view builder UNIONs are compiled in, part-set
// mapping sends enum 47+ to the WheelStyle slot. Pure-DB new enum
// displays nothing. Bridge = DB rows (UpgradeTypes id 61+slot,
// PartEnum 47+slot, area mapping, Upgrades display rows,
// List_UpgradeMod part rows, PartId 11000000+slot*1000+stage)
// + exec-detour append of one UNION per slot to every
// CREATE VIEW ...View_UpgradeParts + platform-owned persistence
// in fh4-mods\platform-upgrades.ini (allocation by stable id,
// fitted/owned per garage id). PI-neutral: custom enum never
// enters part-record creation. Any number of slots (cap 512),
// stages 2..64. Purchase/fit interception: PurchasedParts INSERT
// and Career_Garage fitted UPDATE naming a custom PartId update
// ini + fire on_stage; both are forwarded unchanged and logged
// in full so the first in-game test names the exact shop path.
extern "C" __declspec(dllexport) void FH4PlatformAddSql(const char* sql);
extern "C" __declspec(dllexport) int FH4PlatformCreditsAdd(int amount,const char* reason);
typedef void (*FH4UpgradeStageFn)(void* user,int garage_id,int stage);
struct FH4UpgradeStageDef{ const char* name; const char* description; int price;
 const char* icon; const char* icon_large; };
struct FH4UpgradeDef{ unsigned size; const char* id; const char* name;
 const char* description; int area; const char* icon; const char* icon_large;
 int stage_count; const FH4UpgradeStageDef* stages;
 FH4UpgradeStageFn on_stage; void* user; int camera_part; int preferred_slot; };
struct UpgSlot{ std::string id,mod,name,desc,icon,icon_large; int area=2,slot=-1;
 std::vector<FH4UpgradeStageDef> stages; std::vector<std::string> stage_names,stage_descs,stage_icons,stage_larges;
 FH4UpgradeStageFn on_stage=nullptr; void* user=nullptr; };
static std::vector<UpgSlot*> g_upg_slots;
static SRWLOCK g_upg_lock=SRWLOCK_INIT;
static volatile LONG g_upg_active_garage=0;
static int g_upg_fired_garage[512]={0}; static int g_upg_fired_stage[512];
static volatile LONG64 g_shop_tick=0; static volatile LONG g_ui_event_seq=0;
static void upg_set_active_garage(int garage,const char* via); // 5.2.6 fwd
static void upg_invalidate_owned(int garage,int slot);      // 5.2.6 fwd
static std::wstring upg_ini(){ return g_mods_dir+L"\\platform-upgrades.ini"; }
static std::string upg_esc(const char* t){ std::string o; for(const char* p=t?t:"";*p;p++){ if(*p=='\'')o+="''"; else o+=*p; } return o; }
static int upg_alloc_slot(const char* id,int preferred){
 std::wstring ini=upg_ini(); std::wstring wid(id,id+strlen(id));
 int cur=GetPrivateProfileIntW(L"slots",wid.c_str(),-1,ini.c_str());
 if(cur>=0)return cur;
 // scan existing allocations for max+1 / preferred-free
 static wchar_t buf[65536]; DWORD n=GetPrivateProfileSectionW(L"slots",buf,65536,ini.c_str());
 int mx=-1; bool pref_free=preferred>=0&&preferred<512;
 for(DWORD i=0;i<n;){ wchar_t* e=buf+i; if(!*e)break; wchar_t* eq=wcschr(e,L'='); if(eq){ int v=_wtoi(eq+1); if(v>mx)mx=v; if(v==preferred)pref_free=false; } i+=(DWORD)wcslen(e)+1; }
 int slot=pref_free?preferred:mx+1;
 if(slot>=512){ plat_log("upgrade bridge: slot cap 512 reached, %s rejected\n",id); return -1; }
 wchar_t v[16]; _snwprintf(v,16,L"%d",slot);
 WritePrivateProfileStringW(L"slots",wid.c_str(),v,ini.c_str());
 plat_log("upgrade bridge: allocated slot %d for %s (enum %d type %d part_base %d)\n",
   slot,id,47+slot,61+slot,11000000+slot*1000);
 return slot; }
static void upg_read_car(int garage,const std::string& id,int& fitted,unsigned& lo,unsigned& hi){
 fitted=0; lo=1; hi=0; // stage 0 always owned
 wchar_t sec[64]; _snwprintf(sec,64,L"car.%d",garage);
 std::wstring wid(id.begin(),id.end()); wchar_t buf[128];
 if(GetPrivateProfileStringW(sec,wid.c_str(),L"",buf,128,upg_ini().c_str())>0)
   _snwscanf(buf,128,L"%d,%u,%u",&fitted,&lo,&hi);
 lo|=1u; }
static void upg_write_car(int garage,const std::string& id,int fitted,unsigned lo,unsigned hi){
 wchar_t sec[64]; _snwprintf(sec,64,L"car.%d",garage);
 std::wstring wid(id.begin(),id.end()); wchar_t buf[128];
 _snwprintf(buf,128,L"%d,%u,%u",fitted,lo,hi);
 WritePrivateProfileStringW(sec,wid.c_str(),buf,upg_ini().c_str());
 plat_log("upgrade bridge: car.%d %s fitted=%d owned=%08X%08X\n",garage,id.c_str(),fitted,hi,lo); }

// 5.2.12 preview cursor: UpgradeCarParts vt 0x5188D28 slot197
// (0x1FCBDC0) gets cursor row index on selection change; dataset
// id column = PartId, page+0x5B8 = PartEnum (dump audit).
static volatile LONG g_prev_active=0,g_prev_enum=-1,g_prev_partid=-1,g_prev_level=-1;
static volatile LONG64 g_prev_serial=0; static void* g_prev_page=nullptr;
static void prev_clear(const char* why,void* page){
 if(InterlockedExchange(&g_prev_active,0))
  plat_log("preview clear reason=%s page=%p enum=%ld partid=%ld serial=%lld\n",why,page,(long)g_prev_enum,(long)g_prev_partid,(long long)g_prev_serial);
 g_prev_enum=-1; g_prev_partid=-1; g_prev_level=-1; g_prev_page=nullptr; }
// Icon resolution (5.2.12): NULL=area/stock/inherit default,
// bare name=vanilla shorthand catalogue, GAME:\ verbatim,
// file:<fh4-mods rel .swatchbin>=mediapc Custom via SetFile.
extern "C" __declspec(dllexport) int FH4PlatformSetFile(const char*,const char*,const void*,unsigned);
static std::string icon_area_default(int area,bool large){
 const char* b=area==2?"Platform_Handling\\platform_handling":area==3?"Drivetrain\\drivetrain":area==4?"Tire_Rims\\tires_rims":area==5?"Aero_Appearance\\aero_appearance":area==8?"Conversion\\conversion":area==9?"Motor_Electric\\motorbattery":"Engine_Power\\engine_power";
 return std::string("GAME:\\Media\\UI\\Textures\\Data_Bound\\Upgrade_Parts\\")+b+(large?"_LG_Icon.swatchbin":"_Icon.swatchbin"); }
static std::string icon_derive_large(const std::string& i){
 size_t p=i.rfind("_Icon.swatchbin"); if(p!=std::string::npos)return i.substr(0,p)+"_LG_Icon.swatchbin";
 p=i.rfind(".swatchbin"); if(p==std::string::npos)return i;
 size_t u=i.rfind('_',p); if(u!=std::string::npos&&u+1<p&&isdigit((unsigned char)i[u+1]))
  return i.substr(0,u)+"_LG"+i.substr(u);
 return i.substr(0,p)+"_LG.swatchbin"; }
static const char* icon_folder(const std::string& base){
 static const struct{const char*b,*f;} cat[]={
 {"aero_appearance","Aero_Appearance"},{"front_bumper","Aero_Appearance"},{"hood","Aero_Appearance"},{"rear_bumper","Aero_Appearance"},{"rear_wing","Aero_Appearance"},{"side_skirts","Aero_Appearance"},
 {"conversion","Conversion"},{"conversion_aspiration","Conversion"},{"conversion_body","Conversion"},{"conversion_drivetrain","Conversion"},{"conversion_engine","Conversion"},
 {"clutch","Drivetrain"},{"diff","Drivetrain"},{"driveline","Drivetrain"},{"drivetrain","Drivetrain"},{"transmission","Drivetrain"},
 {"camshaft","Engine_Power"},{"centrifugal_supercharger","Engine_Power"},{"displacement","Engine_Power"},{"engine_power","Engine_Power"},{"exhaust","Engine_Power"},{"flywheel","Engine_Power"},{"fuel_system_carburetor","Engine_Power"},{"fuel_system_injection","Engine_Power"},{"ignition_electronic","Engine_Power"},{"intake","Engine_Power"},{"intercooler","Engine_Power"},{"manifold_throttle_body","Engine_Power"},{"oil_cooling_system","Engine_Power"},{"pistons_compression_FI","Engine_Power"},{"pos_dis_supercharger","Engine_Power"},{"restrictor_plate","Engine_Power"},{"turbo_single","Engine_Power"},{"turbo_twin","Engine_Power"},{"valves","Engine_Power"},{"wankel","Engine_Power"},
 {"motor","Motor_Electric"},{"motorbattery","Motor_Electric"},
 {"anti_roll_bars_front","Platform_Handling"},{"anti_roll_bars_rear","Platform_Handling"},{"brakes","Platform_Handling"},{"chassis_reinforcement","Platform_Handling"},{"platform_handling","Platform_Handling"},{"springs_dampers","Platform_Handling"},{"weight_reduction","Platform_Handling"},
 {"rim_size","Tire_Rims"},{"rim_style","Tire_Rims"},{"tire_compound","Tire_Rims"},{"tire_width","Tire_Rims"},{"tires_rims","Tire_Rims"},{"track_width","Tire_Rims"}};
 for(auto&e:cat)if(base==e.b)return e.f; return nullptr; }
static std::string icon_resolve(UpgSlot* s,const std::string& raw,bool large,int stage,const std::string& fallback,std::string& src){
 if(raw.empty()){ src=stage==0?"stock":(fallback.empty()?"default-area":"inherit");
  if(stage==0)return std::string("GAME:\\Media\\UI\\Textures\\Data_Bound\\Upgrade_Parts\\stock")+(large?"_LG_Icon.swatchbin":"_Icon.swatchbin");
  if(!fallback.empty())return large?icon_derive_large(fallback):fallback;
  return icon_area_default(s->area,large); }
 if(raw.size()>4&&raw.compare(raw.size()-4,4,".png")==0){
  plat_log("upgrade icon WARNING %s stage=%d PNG not supported, ship .swatchbin: %s (fallback used)\n",s->id.c_str(),stage,raw.c_str());
  src="png-rejected"; return icon_resolve(s,"",large,stage,fallback,src); }
 if(raw.rfind("file:",0)==0){ std::string rel=raw.substr(5);
  if(rel.find("..")!=std::string::npos||rel.size()<11||rel.compare(rel.size()-10,10,".swatchbin")!=0){
   plat_log("upgrade icon WARNING %s file: rejected (need fh4-mods rel .swatchbin, no ..): %s\n",s->id.c_str(),raw.c_str());
   src="file-rejected"; return icon_resolve(s,"",large,stage,fallback,src); }
  std::wstring wp=g_mods_dir+L"\\"+std::wstring(rel.begin(),rel.end());
  FILE* f=_wfopen(wp.c_str(),L"rb"); std::string data;
  if(f){ char buf[8192]; size_t n; while((n=fread(buf,1,sizeof buf,f))>0)data.append(buf,n); fclose(f); }
  if(data.empty()){ plat_log("upgrade icon WARNING %s file: missing/empty fh4-mods\\%s (fallback used)\n",s->id.c_str(),rel.c_str());
   src="file-missing"; return icon_resolve(s,"",large,stage,fallback,src); }
  std::string name; for(char c:s->id)name+=(isalnum((unsigned char)c)?c:'_');
  char stagebuf[32]; _snprintf(stagebuf,sizeof stagebuf,"_%d%s_Icon.swatchbin",stage,large?"_LG":"");
  std::string med="UI\\Textures\\Data_Bound\\Upgrade_Parts\\Custom\\"+name+stagebuf;
  unsigned h=2166136261u; for(unsigned char c:data){h^=c;h*=16777619u;}
  int ok=FH4PlatformSetFile(s->mod.c_str(),med.c_str(),data.data(),(unsigned)data.size());
  plat_log("upgrade icon file: %s stage=%d fh4-mods\\%s %zu bytes fnv=%08X -> mediapc\\%s setfile=%d (FH4 swatchbin acceptance unproven until in-game)\n",
   s->id.c_str(),stage,rel.c_str(),data.size(),h,med.c_str(),ok);
  src="file"; return "GAME:\\Media\\UI\\Textures\\Data_Bound\\Upgrade_Parts\\Custom\\"+name+stagebuf; }
 if(raw.find('\\')==std::string::npos&&raw.find(':')==std::string::npos){
  std::string base=raw,suffix="_Icon"; size_t u=raw.rfind('_');
  if(u!=std::string::npos&&u+1<raw.size()&&isdigit((unsigned char)raw[u+1])&&raw.find_first_not_of("0123456789",u+1)==std::string::npos){
   base=raw.substr(0,u); suffix=large?"_LG"+raw.substr(u):raw.substr(u); }
  else if(large)suffix="_LG_Icon";
  const char* folder=icon_folder(base);
  if(!folder){ plat_log("upgrade icon WARNING %s unknown shorthand '%s' (area default used)\n",s->id.c_str(),raw.c_str());
   src="shorthand-unknown"; return icon_area_default(s->area,large); }
  src="shorthand";
  return std::string("GAME:\\Media\\UI\\Textures\\Data_Bound\\Upgrade_Parts\\")+folder+"\\"+base+suffix+".swatchbin"; }
 src="verbatim"; return raw; }
static void upg_queue_rows(UpgSlot* s){
 char sql[4096];
 FH4PlatformAddSql("CREATE TABLE IF NOT EXISTS List_UpgradeMod (Id INTEGER PRIMARY KEY, Ordinal INT, Slot INT, Level INT, IsStock INT, Price INT)");
 std::string src_i,src_l;
 std::string icon_s=icon_resolve(s,s->icon,false,-1,"",src_i);
 std::string large_s=s->icon_large.empty()?icon_derive_large(icon_s):icon_resolve(s,s->icon_large,true,-1,icon_s,src_l);
 if(s->icon_large.empty())src_l="derived-lg";
 const char* icon=icon_s.c_str(); const char* large=large_s.c_str();
 plat_log("upgrade icon %s type raw='%s' -> %s (%s) large -> %s (%s)\n",s->id.c_str(),s->icon.c_str(),icon,src_i.c_str(),large,src_l.c_str());
 { static std::map<std::string,std::string> seen;
   auto it=seen.find(icon_s);
   if(it!=seen.end()&&it->second!=s->id)
    plat_log("upgrade icon WARNING %s icon duplicates %s: %s (tiles indistinguishable)\n",s->id.c_str(),it->second.c_str(),icon);
   else seen[icon_s]=s->id; }
 _snprintf(sql,sizeof sql,"INSERT OR REPLACE INTO UpgradeTypes (id,PartEnum,IsException,DisplayOrder,EverymanUpgradeDisplayOrder,Name,Description,IconPath,ImagePath) VALUES (%d,%d,0,%d,%d,'%s','%s','%s','%s')",
   61+s->slot,47+s->slot,100+s->slot,-1,upg_esc(s->name.c_str()).c_str(),
   upg_esc(s->desc.c_str()).c_str(),upg_esc(icon).c_str(),upg_esc(large).c_str());
 FH4PlatformAddSql(sql);
 _snprintf(sql,sizeof sql,"INSERT OR REPLACE INTO UpgradeAreaForUpgradeType (id,UpgradeAreaId,UpgradeTypeId) VALUES (%d,%d,%d)",
   1000+s->slot,s->area,61+s->slot);
 FH4PlatformAddSql(sql);
 for(size_t i=0;i<s->stages.size();i++){
  std::string ssrc,slsrc;
  std::string si_s=icon_resolve(s,s->stage_icons[i],false,(int)i,icon_s,ssrc);
  std::string sl_s=s->stage_larges[i].empty()?icon_derive_large(si_s):icon_resolve(s,s->stage_larges[i],true,(int)i,si_s,slsrc);
  if(s->stage_larges[i].empty())slsrc="derived-lg";
  const char* si=si_s.c_str(); const char* sl=sl_s.c_str();
  plat_log("upgrade icon %s stage=%zu raw='%s' -> %s (%s) large -> %s (%s)\n",s->id.c_str(),i,s->stage_icons[i].c_str(),si,ssrc.c_str(),sl,slsrc.c_str());
  _snprintf(sql,sizeof sql,"INSERT OR REPLACE INTO Upgrades (id,TypeId,IsException,Name,Level,SortOrder,Description,IconPath,ImagePath) VALUES (%d,%d,0,'%s',%d,%d,'%s','%s','%s')",
    1000+s->slot*64+(int)i,61+s->slot,upg_esc(s->stage_names[i].c_str()).c_str(),(int)i,(int)i,
    upg_esc(s->stage_descs[i].c_str()).c_str(),upg_esc(si).c_str(),upg_esc(sl).c_str());
  FH4PlatformAddSql(sql);
  _snprintf(sql,sizeof sql,"INSERT OR REPLACE INTO List_UpgradeMod (Id,Ordinal,Slot,Level,IsStock,Price) VALUES (%d,0,%d,%d,%d,%d)",
    11000000+s->slot*1000+(int)i,s->slot,(int)i,i==0?1:0,i==0?0:s->stages[i].price);
  FH4PlatformAddSql(sql);
  // 5.2.2: PurchaseSinglePart clamps enum>44 to MotorParts and
  // price-looks-up List_UpgradeMotorParts by PartId; without this
  // row vanilla purchase returns false (no charge/owned/fit).
  _snprintf(sql,sizeof sql,"INSERT OR REPLACE INTO List_UpgradeMotorParts (Id,MotorID,Level,IsStock,ManufacturerID,MassDiff,WeightDistDiff,Price,TorqueScale) VALUES (%d,-1,%d,%d,-1,0,0,%d,1)",
    11000000+s->slot*1000+(int)i,(int)i,i==0?1:0,i==0?0:s->stages[i].price);
  FH4PlatformAddSql(sql);
 }
 plat_log("upgrade bridge: queued DB rows slot=%d id=%s area=%d stages=%zu\n",
   s->slot,s->id.c_str(),s->area,s->stages.size()); }
extern "C" __declspec(dllexport) int FH4PlatformRegisterUpgrade(const char* mod,const FH4UpgradeDef* def){
 if(!mod||!def||def->size<sizeof(FH4UpgradeDef)||!def->id||!def->id[0]||!def->name||
    def->stage_count<2||def->stage_count>64||!def->stages){
   plat_log("upgrade bridge: registration REJECTED mod=%s id=%s stages=%d (need size/id/name, 2..64 stages)\n",
     mod?mod:"(null)",def&&def->id?def->id:"(null)",def?def->stage_count:-1); return -1; }
 if(!(def->area==1||def->area==2||def->area==3||def->area==4||def->area==5||def->area==8||def->area==9)){
   plat_log("upgrade bridge: registration REJECTED %s area=%d (valid 1,2,3,4,5,8,9)\n",def->id,def->area); return -1; }
 AcquireSRWLockExclusive(&g_upg_lock);
 UpgSlot* s=nullptr;
 for(auto* x:g_upg_slots) if(x->id==def->id) s=x;
 if(s&&s->mod!=mod){ ReleaseSRWLockExclusive(&g_upg_lock);
   plat_log("upgrade bridge: duplicate id %s from %s rejected (owned by %s slot %d)\n",def->id,mod,s->mod.c_str(),s->slot); return -1; }
 if(!s){ s=new UpgSlot(); s->id=def->id; s->mod=mod;
   s->slot=upg_alloc_slot(def->id,def->preferred_slot);
   if(s->slot<0){ delete s; ReleaseSRWLockExclusive(&g_upg_lock); return -1; }
   g_upg_slots.push_back(s); }
 s->name=def->name; s->desc=def->description?def->description:""; s->area=def->area;
 s->icon=def->icon?def->icon:""; s->icon_large=def->icon_large?def->icon_large:"";
 s->on_stage=def->on_stage; s->user=def->user;
 s->stages.assign(def->stages,def->stages+def->stage_count);
 s->stage_names.clear(); s->stage_descs.clear(); s->stage_icons.clear(); s->stage_larges.clear();
 for(int i=0;i<def->stage_count;i++){
   s->stage_names.push_back(def->stages[i].name?def->stages[i].name:"");
   s->stage_descs.push_back(def->stages[i].description?def->stages[i].description:"");
   s->stage_icons.push_back(def->stages[i].icon?def->stages[i].icon:"");
   s->stage_larges.push_back(def->stages[i].icon_large?def->stages[i].icon_large:""); }
 int slot=s->slot;
 ReleaseSRWLockExclusive(&g_upg_lock);
 upg_queue_rows(s);
 plat_log("upgrade bridge: registered %s by %s slot=%d enum=%d area=%d stages=%d\n",
   def->id,mod,slot,47+slot,def->area,def->stage_count);
 return slot; }
extern "C" __declspec(dllexport) int FH4PlatformUpgradeActiveGarage(){ return g_upg_active_garage; }
extern "C" __declspec(dllexport) int FH4PlatformUpgradeStage(int handle,int garage_id){
 if(garage_id<=0)garage_id=g_upg_active_garage;
 AcquireSRWLockShared(&g_upg_lock);
 std::string id; for(auto* x:g_upg_slots) if(x->slot==handle) id=x->id;
 ReleaseSRWLockShared(&g_upg_lock);
 if(id.empty()||garage_id<=0)return 0;
 int fitted; unsigned lo,hi; upg_read_car(garage_id,id,fitted,lo,hi); return fitted; }
extern "C" __declspec(dllexport) int FH4PlatformUpgradePreviewStage(int handle){
 if(!g_prev_active||g_prev_enum!=47+handle)return -1;
 int stage=(int)g_prev_partid-(11000000+handle*1000);
 return (stage>=0&&stage<64)?stage:-1; }
extern "C" __declspec(dllexport) long long FH4PlatformUpgradePreviewSerial(){ return g_prev_serial; }
extern "C" __declspec(dllexport) void FH4PlatformUpgradeImport(int handle,int garage_id,int ordinal,int stage,unsigned owned_lo){
 AcquireSRWLockShared(&g_upg_lock);
 std::string id; for(auto* x:g_upg_slots) if(x->slot==handle) id=x->id;
 ReleaseSRWLockShared(&g_upg_lock);
 if(id.empty()||garage_id<=0){ plat_log("upgrade bridge: import ignored handle=%d garage=%d\n",handle,garage_id); return; }
 int fitted; unsigned lo,hi; upg_read_car(garage_id,id,fitted,lo,hi);
 if(lo==1&&fitted==0){ upg_write_car(garage_id,id,stage,owned_lo|1u,hi);
   plat_log("upgrade bridge: imported %s garage=%d ordinal=%d stage=%d owned_lo=%08X\n",id.c_str(),garage_id,ordinal,stage,owned_lo); }
 else plat_log("upgrade bridge: import skipped %s garage=%d (already has platform state fitted=%d)\n",id.c_str(),garage_id,fitted); }
// Exec-detour helpers (game thread).
static std::string upg_view_unions(){
 AcquireSRWLockShared(&g_upg_lock);
 std::string o;
 for(auto* s:g_upg_slots){ char b[256];
   _snprintf(b,sizeof b," UNION SELECT %d, Id, Ordinal, IsStock, Level, NULL, Price, 0 FROM List_UpgradeMod WHERE Slot=%d",
     47+s->slot,s->slot); o+=b; }
 ReleaseSRWLockShared(&g_upg_lock); return o; }
static UpgSlot* upg_by_partid(long long partid,int& stage){
 if(partid<11000000||partid>=11000000+512*1000)return nullptr;
 int slot=(int)((partid-11000000)/1000); stage=(int)((partid-11000000)%1000);
 for(auto* s:g_upg_slots) if(s->slot==slot&&stage<(int)s->stages.size())return s;
 return nullptr; }
static void upg_note_fit(int garage,long long partid,const char* via){
 int stage=-1; AcquireSRWLockShared(&g_upg_lock);
 UpgSlot* s=upg_by_partid(partid,stage);
 std::string id=s?s->id:""; FH4UpgradeStageFn cb=s?s->on_stage:nullptr; void* user=s?s->user:nullptr;
 ReleaseSRWLockShared(&g_upg_lock);
 if(id.empty()){ plat_log("upgrade bridge: %s custom PartId %lld garage=%d but no registered slot (mod removed?)\n",via,partid,garage); return; }
 if(garage>0)upg_set_active_garage(garage,via);
 int fitted; unsigned lo,hi; upg_read_car(garage,id,fitted,lo,hi);
 if(stage<32)lo|=(1u<<stage); else hi|=(1u<<(stage-32));
 upg_write_car(garage,id,stage,lo,hi);
 plat_log("upgrade bridge: fit via %s %s garage=%d stage=%d partid=%lld\n",via,id.c_str(),garage,stage,partid);
 // 5.2.6: ensure owned row on fit too. No exec self here, so
 // queue DELETE+plain INSERT (runs at next exec batch, before
 // the shop re-query) and invalidate the session guard so the
 // next shop query re-ensures every owned stage with logging.
 { int slot=(int)((partid-11000000)/1000); char q[512];
   _snprintf(q,sizeof q,"DELETE FROM Profile0_Career_PurchasedParts WHERE GarageId=%d AND PartEnum=%d AND PartId=%lld",garage,47+slot,partid);
   FH4PlatformAddSql(q);
   _snprintf(q,sizeof q,"INSERT INTO Profile0_Career_PurchasedParts (GarageId,PartEnum,PartId,ManufacturerId,PricePaid) VALUES (%d,%d,%lld,-1,0)",garage,47+slot,partid);
   FH4PlatformAddSql(q);
   upg_invalidate_owned(garage,slot);
   plat_log("upgrade bridge: owned ensure queued on fit %s garage=%d slot=%d stage=%d (DELETE+INSERT via AddSql)\n",id.c_str(),garage,slot,stage); }
 if(cb)cb(user,garage,stage); }
// ---- 5.1.9 AddTuningRow: native tuning-menu sliders, selectable page ----
// Audit: one page A_TuningOptions, nine tabs, rows are
// SliderViewModel/TuningHeader objects in per-tab Options
// collections (no per-row descriptors). Route A: swap Options
// getter (0x7F436F0) + Slider Value setter (0x7F42170) +
// Tuning getter (0x7F437F0, capture TuningVM for tab identity),
// manufacture own header+slider, insert into the tab collection.
// Page is REQUIRED and validated; unknown page (incl. "engine",
// which FH4 does not have) rejects loudly, NO silent fallback.
// Per-car value: platform-tuning.ini [car.<garage>] mod.key, or
// mod get/set callbacks. visible(garage)==0 removes row+band.
// Garage id = last purchase/fit SQL garage (ActiveGarage);
// loaner distinction unproven, row hidden at garage 0 unless a
// visible callback opts in. Callbacks on UI thread.
extern "C" __declspec(dllexport) void* FH4PlatformMakeLiteral(const wchar_t* text);
extern "C" __declspec(dllexport) void FH4PlatformStringAddRef(void* o);
extern "C" __declspec(dllexport) void FH4PlatformStringRelease(void* o);
typedef float (*FH4TuningGetFn)(void* user,int garage_id);
typedef void (*FH4TuningSetFn)(void* user,int garage_id,float v);
typedef int (*FH4TuningVisibleFn)(void* user,int garage_id);
struct FH4TuningRowDef{ unsigned size; const char* key; const char* page;
 const char* label; const char* help; float min,max,step; int decimals;
 float default_value; FH4TuningGetFn get; FH4TuningSetFn set;
 FH4TuningVisibleFn visible; void* user; };
struct TuneRow{ std::string mod,key,page,label,help,band,row,unit;
 float mn,mx,step,def; int decimals,tab;
 FH4TuningGetFn get; FH4TuningSetFn set; FH4TuningVisibleFn visible; void* user;
 void* slider=nullptr; void* header=nullptr; float normalized=0;
 void* inserted_coll=nullptr; bool inserted=false; bool absent_logged=false; };
static std::vector<TuneRow*> g_tune_rows;
static SRWLOCK g_tune_lock=SRWLOCK_INIT;
static const char* kTunePages[9]={"tires","gearing","alignment","antirollbars",
 "springs","damping","aero","brakes","differential"};
static std::wstring tune_ini(){ return g_mods_dir+L"\\platform-tuning.ini"; }
static float tune_clamp_step(TuneRow* r,float v){
 if(v<r->mn)v=r->mn; if(v>r->mx)v=r->mx;
 if(r->step>0){ float n=(v-r->mn)/r->step; n=(float)(int)(n+0.5f); v=r->mn+n*r->step;
   if(v>r->mx)v=r->mx; }
 return v; }
static float tune_get(TuneRow* r,int garage){
 float v=r->get?r->get(r->user,garage):r->def;
 if(!r->get&&garage>0){
   wchar_t sec[64]; _snwprintf(sec,64,L"car.%d",garage);
   std::string k=r->mod+"."+r->key; std::wstring wk(k.begin(),k.end());
   wchar_t buf[64];
   if(GetPrivateProfileStringW(sec,wk.c_str(),L"",buf,64,tune_ini().c_str())>0){
     wchar_t* e=nullptr; double d=_wcstod_l(buf,&e,_create_locale(LC_ALL,"C"));
     if(e!=buf&&!*e)v=(float)d; } }
 return tune_clamp_step(r,v); }
static void tune_set(TuneRow* r,int garage,float v){
 v=tune_clamp_step(r,v);
 if(r->set)r->set(r->user,garage,v);
 else if(garage>0){
   wchar_t sec[64]; _snwprintf(sec,64,L"car.%d",garage);
   std::string k=r->mod+"."+r->key; std::wstring wk(k.begin(),k.end());
   wchar_t buf[64]; _snwprintf_l(buf,64,L"%.6g",_create_locale(LC_ALL,"C"),(double)v);
   WritePrivateProfileStringW(sec,wk.c_str(),buf,tune_ini().c_str()); }
 plat_log("tuning row set %s/%s garage=%d value=%.4f\\n",r->mod.c_str(),r->key.c_str(),garage,v); }
static std::wstring widen(const std::string& s){ return std::wstring(s.begin(),s.end()); }
// 5.2.8 dump audit (fh4_image.bin): category/slider/header
// Title objects are NOT literal strings. Vanilla builds them as
// MakeLoc("Tuning",hash) -> convert 0x3AACCF0, yielding a
// 0x38-byte string object (vt RVA 0x5B9BBF8, refcount +8,
// type +0x10, wchar_t* text +0x20, length +0x28, source string
// +0x30). Literal objects (vt 0x5B58A18) instead hold the
// wchar_t* buffer at +8 / capacity +0x10 and have no refcount:
// passing one to the slider/header ctor (which incs [obj+8])
// corrupts the buffer pointer. So manufacture converted
// strings exactly like vanilla: literal -> 0x3AACCF0 convert
// (it addrefs the source and keeps it at +0x30, text via
// source vt[7]) -> release our literal ref. The ctor incs the
// converted ref; drop our tmp ref after, like vanilla sites.
static void tune_decref(void* o){
 if(o&&!IsBadReadPtr(o,0x10)&&--*(int*)((char*)o+8)==0){
   unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
   ((void(*)(void*))(base+0x4B0570))(o); } }
static void* tune_make_string(const std::string& text){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 void* lit=FH4PlatformMakeLiteral(widen(text).c_str());
 if(!lit)return nullptr;
 // 5.2.9 use-after-free fix: MakeLiteral returns refcount 0 (the
 // vanilla addref is missing from its contract; popup callers add
 // their own compensating addrefs, so the contract itself stays
 // unchanged in this build). Balance here: addref 0->1, convert
 // addrefs the source 1->2, our release below 2->1, and the
 // converted string keeps the literal alive at +0x30. Releasing
 // the 0-refcount literal freed the buffer and tuning labels
 // rendered as garbage ("Root"/boxes).
 FH4PlatformStringAddRef(lit);
 void* conv=nullptr;
 typedef void* (*ConvertFn)(void**,void**);
 ((ConvertFn)(base+0x3AACCF0))(&conv,&lit);
 FH4PlatformStringRelease(lit);
 return conv; }
static void tune_make_objects(TuneRow* r){
 if(r->slider)return;
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void* (*AllocFn)(size_t,void*);
 AllocFn alloc=(AllocFn)(base+0x3B2B1F0);
 void* title=tune_make_string(r->row);
 void* help=tune_make_string(r->help);
 r->slider=alloc(0xA8,base+0x7F40340);
 if(r->slider){
   typedef void (*SliderCtor)(void*,void*,void*,int,int,int,int,int);
   ((SliderCtor)(base+0x1F70640))(r->slider,title,help,0,0,r->decimals,0,0); }
 tune_decref(title); tune_decref(help);
 char mnb[32],mxb[32];
 _snprintf(mnb,32,"%g",(double)r->mn); _snprintf(mxb,32,"%g",(double)r->mx);
 void* band=tune_make_string(r->band);
 void* mn=tune_make_string(mnb);
 void* mx=tune_make_string(mxb);
 void* unit=tune_make_string(r->unit);
 r->header=alloc(0x50,base+0x7F402A0);
 if(r->header){
   typedef void (*HeaderCtor)(void*,void*,void*,void*,void*);
   ((HeaderCtor)(base+0x1F72AD0))(r->header,band,mn,mx,unit); }
 tune_decref(band); tune_decref(mn); tune_decref(mx); tune_decref(unit);
 plat_log("tuning row objects %s/%s slider=%p header=%p title=%p\n",
   r->mod.c_str(),r->key.c_str(),r->slider,r->header,title); }
// Collection layout (5.2.8 audit, ctor 0x1F703F0/0x18E9A60,
// Insert vt[9] 0x1F85D40/0x18F9250, RemoveAt vt[13]
// 0x1F91EE0/0x19013A0, iface Add coll+0x28 vt[0]
// 0x1F79E90/0x18F04D0): object 0x50 bytes, vt +0, refcount
// +8, type descriptor +0x10 (the "vt-like" field in the log),
// interface vtables at +0x28/+0x30/+0x38/+0x40 (the "static"
// fields; there is no element array in the object itself),
// inner list +0x48. Inner: array object +0x20, count +0x28,
// version +0x2C. Array object: elements wchar-sized ptr array
// +0x20, capacity +0x28. Add = main vt[9] Insert(count,item)
// (proven in page ctor 0x1F8ACB0 for Categories and inside
// the Options iface Add); it grows, stores, incs item ref,
// count++, raises CollectionChanged. Remove = vt[13]
// RemoveAt(index). Enumerate via elements/count below.
static bool tune_coll_elems(void* coll,void*** elems_out,int* count_out){
 if(elems_out)*elems_out=nullptr; if(count_out)*count_out=-1;
 if(!coll||IsBadReadPtr(coll,0x50))return false;
 void* inner=*(void**)((char*)coll+0x48);
 if(!inner||IsBadReadPtr(inner,0x30))return false;
 void* arr=*(void**)((char*)inner+0x20);
 if(!arr||IsBadReadPtr(arr,0x30))return false;
 int count=*(int*)((char*)inner+0x28);
 int cap=*(int*)((char*)arr+0x28);
 void** elems=*(void***)((char*)arr+0x20);
 if(count<0||count>4096||cap<count||cap>65536)return false;
 if(count>0&&(!elems||IsBadReadPtr(elems,(size_t)count*8)))return false;
 if(elems_out)*elems_out=elems;
 if(count_out)*count_out=count;
 return true; }
static int tune_coll_index(void* coll,void* item){
 void** elems=nullptr; int count=-1;
 if(!item||!tune_coll_elems(coll,&elems,&count))return -1;
 for(int i=0;i<count;i++)if(elems[i]==item)return i;
 return -1; }
static int tune_coll_find(void* coll,void* item,int* count_out){
 void** elems=nullptr; int count=-1;
 bool ok=tune_coll_elems(coll,&elems,&count);
 if(count_out)*count_out=ok?count:-1;
 if(!ok||!item)return -1;
 for(int i=0;i<count;i++)if(elems[i]==item)return i;
 return -1; }
static unsigned tune_rva(void* p){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 return p?(unsigned)((unsigned char*)p-base):0; }
static void tune_coll_add(void* coll,void* item,const char* what){
 void** elems=nullptr; int count=-1;
 if(!item||!tune_coll_elems(coll,&elems,&count)){
   plat_log("tuning coll add %s coll=%p item=%p REJECTED (bad collection layout)\n",
     what,coll,item); return; }
 void** vt=*(void***)coll;
 plat_log("tuning coll add %s coll=%p vt_rva=0x%X type_rva=0x%X count=%d item=%p insert_rva=0x%X\n",
   what,coll,tune_rva(vt),tune_rva(*(void**)((char*)coll+0x10)),count,item,
   vt&&!IsBadReadPtr(vt,0x50)?tune_rva(vt[9]):0);
 if(vt&&!IsBadReadPtr(vt,0x50)&&vt[9])
   ((void(*)(void*,int,void*))vt[9])(coll,count,item); }
static void tune_coll_remove(void* coll,void* item,const char* what){
 int idx=tune_coll_index(coll,item);
 void** elems=nullptr; int count=-1; tune_coll_elems(coll,&elems,&count);
 plat_log("tuning coll remove %s coll=%p item=%p index=%d count=%d\n",
   what,coll,item,idx,count);
 if(idx<0||!coll||IsBadReadPtr(coll,8))return;
 void** vt=*(void***)coll;
 if(vt&&!IsBadReadPtr(vt,0x70)&&vt[13])
   ((void(*)(void*,int))vt[13])(coll,idx); }
static void* g_orig_options_get=nullptr;
static void* g_orig_categories_get=nullptr;
static void* g_categories_coll=nullptr; // captured via Categories getter
static void* g_categories_page=nullptr;
static void* g_tune_vm=nullptr;          // page+0xDF8 TuningVM
static void* g_tune_vm_colls[9]={0};     // VM+0x50..+0x90 tab collections
static void* g_tune_cat_objs[9]={0};     // Categories elements in order
static volatile LONG g_tune_getter_tid=0; // reentrancy guard (Insert notify)
// 5.2.8 dump audit (fh4_image.bin, base 0x7FF6D9950000):
// TuneCategoryDataItem type 0x7F40160: Title desc 0x7F43670
// getter 0x1F83F20 reads obj+0x48, Options desc 0x7F436F0
// getter 0x1F82240 reads obj+0x50. TuneMenu page type
// 0x7F40200: Categories desc 0x7F438F0 getter 0x1F80150 reads
// page+0x3D8, Tuning desc 0x7F437F0 reads page+0xDF8 (never
// bound in A_TuningOptions.xaml). Categories are constructed
// in page ctor 0x1F8ACB0 in TuningVM collection order
// VM+0x50,+0x58,...,+0x90, which the TuningVM type 0x7F403E0
// property list names Tires,Gearing,Alignment,AntiRollBars,
// Springs,Damping,Aero,Brakes,Differential = kTunePages.
// Title hashes ("Tuning" table): a501f8fd 0d42ea59 83ddad6b
// 9630c994 bd88f4c0 2d44fa39 aaca0683 1762734c 2b26ae75.
// Titles are localized converted strings (text +0x20, see
// tune_make_string), so keyword matching is locale-dependent
// and only a cross-check: tab identity is the category index
// in the Categories collection, cross-checked against the
// Options collection pointer vs VM+0x50..+0x90. Slider Title
// obj +0x70 / Help +0x80, header Title +0x30 (converted
// strings, same layout).
static bool tune_read_literal(void* lit,char* out,int cap){
 out[0]=0; if(!lit||IsBadReadPtr(lit,0x38))return false;
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 void* vt=*(void**)lit;
 const wchar_t* w=nullptr; int len=-1;
 if(vt==base+0x5B9BBF8){          // converted string
   w=*(const wchar_t**)((char*)lit+0x20);
   len=*(int*)((char*)lit+0x28);
 } else if(vt==base+0x5B58A18){   // literal string
   w=*(const wchar_t**)((char*)lit+8);
 } else if(vt==base+0x5B589A0){   // localized string: vt[7] text
   void** v=*(void***)lit;
   if(v&&!IsBadReadPtr(v,0x40)&&v[7])
     w=((const wchar_t*(*)(void*))v[7])(lit);
 } else {
   // Unknown string kind: log its vtable once via caller title
   // dump; do not guess an offset (that was the title='' bug).
   return false; }
 if(!w||IsBadReadPtr(w,2))return false;
 if(len<0||len>512)len=512;
 int n=0; for(;n<cap-1&&n<len&&n<96;n++){ wchar_t c=w[n];
   if(IsBadReadPtr(w+n,2))return false;
   if(!c)break; out[n]=(c>=32&&c<127)?(char)c:'?'; }
 out[n]=0; return n>0; }
static unsigned tune_str_vt_rva(void* lit){
 if(!lit||IsBadReadPtr(lit,8))return 0;
 return tune_rva(*(void**)lit); }
static int tune_tab_from_title(const char* t){
 std::string l=t?t:""; for(auto&c:l)c=(char)tolower((unsigned char)c);
 struct Kw{int tab;const char* kw;};
 static const Kw kws[]={{3,"anti-roll"},{3,"antiroll"},{3,"sway"},
  {8,"differential"},{2,"alignment"},{2,"camber"},{5,"damping"},
  {5,"rebound"},{4,"spring"},{1,"gearing"},{1,"gear"},{7,"brake"},
  {6,"aero"},{6,"downforce"},{0,"tire"},{0,"tyre"}};
 for(auto&k:kws)if(l.find(k.kw)!=std::string::npos)return k.tab;
 return -1; }
static void* tune_categories_getter(void* out,void* desc,void* obj){
 typedef void* (*GetFn)(void*,void*,void*);
 void* ret=((GetFn)g_orig_categories_get)(out,desc,obj);
 void* coll=out?*(void**)out:nullptr;
 if(coll&&(coll!=g_categories_coll||obj!=g_categories_page)){
  g_categories_coll=coll; g_categories_page=obj;
  void** elems=nullptr; int count=-1;
  bool ok=tune_coll_elems(coll,&elems,&count);
  void* vm=(obj&&!IsBadReadPtr(obj,0xE00))?*(void**)((char*)obj+0xDF8):nullptr;
  g_tune_vm=vm;
  for(int i=0;i<9;i++){
    g_tune_vm_colls[i]=(vm&&!IsBadReadPtr(vm,0x98))?
      *(void**)((char*)vm+0x50+i*8):nullptr;
    g_tune_cat_objs[i]=(ok&&i<count)?elems[i]:nullptr; }
  plat_log("tuning Categories getter page=%p coll=%p vt_rva=0x%X type_rva=0x%X count=%d vm=%p\n",
    obj,coll,tune_rva(*(void**)coll),
    tune_rva(*(void**)((char*)coll+0x10)),count,vm);
  if(ok)for(int i=0;i<count;i++){
    void* e=elems[i]; char title[128]="";
    void* lit=(e&&!IsBadReadPtr(e,0x58))?*(void**)((char*)e+0x48):nullptr;
    void* opts=(e&&!IsBadReadPtr(e,0x58))?*(void**)((char*)e+0x50):nullptr;
    tune_read_literal(lit,title,sizeof title);
    void** oe=nullptr; int ocount=-1; tune_coll_elems(opts,&oe,&ocount);
    plat_log("tuning category[%d] page=%s obj=%p title='%s' title_vt_rva=0x%X options=%p options_count=%d vm_coll=%p match=%d\n",
      i,i<9?kTunePages[i]:"?",e,title,tune_str_vt_rva(lit),opts,ocount,
      i<9?g_tune_vm_colls[i]:nullptr,
      (i<9&&opts&&opts==g_tune_vm_colls[i])?1:0); } }
 return ret; }
static void* tune_options_getter(void* out,void* desc,void* obj){
 typedef void* (*GetFn)(void*,void*,void*);
 void* ret=((GetFn)g_orig_options_get)(out,desc,obj);
 void* coll=out?*(void**)out:nullptr;
 // Insert raises CollectionChanged, which can re-enter this
 // getter on the same thread; SRW exclusive is not recursive.
 LONG tid=(LONG)GetCurrentThreadId();
 if(g_tune_getter_tid==tid)return ret;
 InterlockedExchange(&g_tune_getter_tid,tid);
 int garage=g_upg_active_garage;
 // Tab identity, independent signals, all logged. Primary:
 // category index in Categories collection (construction
 // order = kTunePages, proven in page ctor). Cross-check:
 // Options coll pointer vs TuningVM tab collections, and
 // category obj vs captured category array. Title/content
 // keywords are locale-dependent, last resort only.
 int idx_tab=tune_coll_index(g_categories_coll,obj);
 int vm_tab=-1, cat_tab=-1;
 for(int i=0;i<9;i++){
   if(coll&&g_tune_vm_colls[i]==coll)vm_tab=i;
   if(obj&&g_tune_cat_objs[i]==obj)cat_tab=i; }
 char title[128]=""; void* title_lit=nullptr;
 if(obj&&!IsBadReadPtr(obj,0x58)){ title_lit=*(void**)((char*)obj+0x48);
   tune_read_literal(title_lit,title,sizeof title); }
 int title_tab=tune_tab_from_title(title);
 int content_tab=-1; char content_title[128]="";
 { void** elems=nullptr; int count=-1;
   if(tune_coll_elems(coll,&elems,&count)){
     unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
     for(int i=0;i<count&&content_tab<0;i++){
       void* e=elems[i]; if(!e||IsBadReadPtr(e,0x88))continue;
       void* vt=*(void**)e; char t[128];
       void* lit=nullptr;
       if(vt==base+0x517DAC8)lit=*(void**)((char*)e+0x70);       // slider Title
       else if(vt==base+0x517EBB8)lit=*(void**)((char*)e+0x30);  // header Title
       else continue;
       if(tune_read_literal(lit,t,sizeof t)){
         int tb=tune_tab_from_title(t);
         if(tb>=0){ content_tab=tb;
           _snprintf(content_title,sizeof content_title,"%s",t); } } } } }
 int tab=-1; const char* tab_src="UNRESOLVED";
 if(idx_tab>=0&&idx_tab<9){ tab=idx_tab; tab_src="categories-index"; }
 else if(vm_tab>=0){ tab=vm_tab; tab_src="vm-coll"; }
 else if(cat_tab>=0){ tab=cat_tab; tab_src="category-obj"; }
 else if(title_tab>=0){ tab=title_tab; tab_src="category-title"; }
 else if(content_tab>=0){ tab=content_tab; tab_src="coll-content"; }
 { static void* seen_coll[64]={0}; static void* seen_obj[64]={0};
   static int seen_tab[64]={0}; static int seen_garage[64]={0};
   static int seen_n=0; bool known=false;
   for(int i=0;i<seen_n;i++)if(seen_coll[i]==coll&&seen_obj[i]==obj&&
     seen_tab[i]==tab&&seen_garage[i]==garage)known=true;
   if(!known){ if(seen_n<64){ seen_coll[seen_n]=coll; seen_obj[seen_n]=obj;
       seen_tab[seen_n]=tab; seen_garage[seen_n]=garage; seen_n++; }
     void** elems=nullptr; int count=-1; tune_coll_elems(coll,&elems,&count);
     plat_log("tuning Options getter obj=%p coll=%p count=%d title='%s' title_vt_rva=0x%X idx_tab=%d vm_tab=%d cat_tab=%d title_tab=%d content_tab=%d content='%s' tab=%d page=%s (%s) garage=%d categories_coll=%p tid=%lu\n",
       obj,coll,count,title,tune_str_vt_rva(title_lit),idx_tab,vm_tab,cat_tab,
       title_tab,content_tab,content_title,tab,
       tab>=0?kTunePages[tab]:"?",tab_src,garage,g_categories_coll,
       GetCurrentThreadId()); } }
 if(tab<0||!coll){
   if(coll)plat_log("tuning Options getter: tab UNRESOLVED obj=%p coll=%p title='%s' - rows NOT inserted (will retry next getter)\n",obj,coll,title);
   InterlockedExchange(&g_tune_getter_tid,0);
   return ret; }
 AcquireSRWLockExclusive(&g_tune_lock);
 for(auto* r:g_tune_rows){
   if(r->tab!=tab)continue;
   bool vis=r->visible?r->visible(r->user,garage)!=0:garage>0;
   int cnt=-1; int present_idx=r->slider?tune_coll_find(coll,r->slider,&cnt):-1;
   bool present=present_idx>=0;
   if(vis&&!present){
     tune_make_objects(r);
     float v=tune_get(r,garage);
     r->normalized=r->mx>r->mn?(v-r->mn)/(r->mx-r->mn):0;
     unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
     typedef void (*BindFn)(void*,float*,int,float,float,float,float);
     if(r->slider)((BindFn)(base+0x1F921C0))(r->slider,&r->normalized,0,r->mn,r->mx,r->step*10,r->step);
     if(r->header&&tune_coll_index(coll,r->header)<0)
       tune_coll_add(coll,r->header,"header");
     tune_coll_add(coll,r->slider,"slider");
     int cnt2=-1; int idx2=tune_coll_find(coll,r->slider,&cnt2);
     r->inserted=idx2>=0; r->inserted_coll=idx2>=0?coll:nullptr;
     plat_log("tuning row insert %s/%s page=%s tab=%d garage=%d value=%.4f verify=%s index=%d coll_count=%d\n",
       r->mod.c_str(),r->key.c_str(),r->page.c_str(),tab,garage,v,
       idx2>=0?"PRESENT":"ABSENT-AFTER-ADD (will retry next getter)",idx2,cnt2);
   } else if(vis&&present){
     if(!r->inserted||r->inserted_coll!=coll){
       r->inserted=true; r->inserted_coll=coll;
       plat_log("tuning row present %s/%s page=%s tab=%d garage=%d index=%d coll_count=%d\n",
         r->mod.c_str(),r->key.c_str(),r->page.c_str(),tab,garage,present_idx,cnt); }
   } else if(!vis&&present){
     tune_coll_remove(coll,r->slider,"slider");
     tune_coll_remove(coll,r->header,"header");
     r->inserted=false; r->inserted_coll=nullptr;
     plat_log("tuning row removed (not visible) %s/%s garage=%d\n",
       r->mod.c_str(),r->key.c_str(),garage);
   } else if(!vis&&!r->absent_logged){
     r->absent_logged=true;
     plat_log("tuning row hidden %s/%s page=%s tab=%d garage=%d (visible=0)\n",
       r->mod.c_str(),r->key.c_str(),r->page.c_str(),tab,garage);
   } }
 ReleaseSRWLockExclusive(&g_tune_lock);
 InterlockedExchange(&g_tune_getter_tid,0);
 return ret; }
static void* g_orig_value_set=nullptr;
static void tune_value_setter(void* desc,void* obj,void* boxed){
 typedef void (*SetFn)(void*,void*,void*);
 ((SetFn)g_orig_value_set)(desc,obj,boxed);
 AcquireSRWLockShared(&g_tune_lock);
 for(auto* r:g_tune_rows) if(r->slider&&r->slider==obj){
   float v=r->mn+(r->mx-r->mn)*r->normalized;
   ReleaseSRWLockShared(&g_tune_lock);
   tune_set(r,g_upg_active_garage,v);
   return; }
 ReleaseSRWLockShared(&g_tune_lock); }
static void* g_orig_tuning_get=nullptr;
static void* tune_tuning_getter(void* out,void* desc,void* obj){
 typedef void* (*GetFn)(void*,void*,void*);
 void* ret=((GetFn)g_orig_tuning_get)(out,desc,obj);
 void* vm=out?*(void**)out:nullptr;
 if(vm&&vm!=g_tune_vm){ g_tune_vm=vm;
   plat_log("tuning VM captured %p (tab collections +0x50..+0x90)\\n",vm); }
 return ret; }
static volatile LONG g_tune_hooks=0;
static void tune_install_hooks(){
 if(InterlockedCompareExchange(&g_tune_hooks,1,0)!=0)return;
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 g_orig_options_get=*(void**)(base+0x7F436F0+0x40);
 *(void**)(base+0x7F436F0+0x40)=(void*)tune_options_getter;
 g_orig_value_set=*(void**)(base+0x7F42170+0x48);
 *(void**)(base+0x7F42170+0x48)=(void*)tune_value_setter;
 g_orig_tuning_get=*(void**)(base+0x7F437F0+0x40);
 *(void**)(base+0x7F437F0+0x40)=(void*)tune_tuning_getter;
 // 5.2.6: Categories is the bound property (Tuning never is);
 // capturing its collection gives category index = tab.
 g_orig_categories_get=*(void**)(base+0x7F438F0+0x40);
 *(void**)(base+0x7F438F0+0x40)=(void*)tune_categories_getter;
 plat_log("tuning hooks installed options_get=%p value_set=%p tuning_get=%p categories_get=%p\n",
   g_orig_options_get,g_orig_value_set,g_orig_tuning_get,g_orig_categories_get); }
extern "C" __declspec(dllexport) int FH4PlatformTuningGarage(){ return g_upg_active_garage; }
extern "C" __declspec(dllexport) int FH4PlatformAddTuningRow(const char* mod,const FH4TuningRowDef* def){
 if(!mod||!def||def->size<sizeof(FH4TuningRowDef)||!def->key||!def->key[0]||!def->label){
   plat_log("tuning row REJECTED mod=%s key=%s (need size/key/label)\\n",
     mod?mod:"(null)",def&&def->key?def->key:"(null)"); return 0; }
 std::string page=def->page?def->page:"";
 for(auto&c:page)c=(char)tolower((unsigned char)c);
 int tab=-1; for(int i=0;i<9;i++)if(page==kTunePages[i])tab=i;
 if(tab<0){
   plat_log("tuning row REJECTED %s/%s page='%s' unavailable in FH4 (valid: tires gearing alignment antirollbars springs damping aero brakes differential; no ENGINE tab, NO fallback)\\n",
     mod,def->key,def->page?def->page:"(null)"); return 0; }
 if(!(def->max>def->min)||def->step<=0||def->decimals<0||def->decimals>3){
   plat_log("tuning row REJECTED %s/%s range %.4f..%.4f step %.4f decimals %d\\n",
     mod,def->key,def->min,def->max,def->step,def->decimals); return 0; }
 AcquireSRWLockExclusive(&g_tune_lock);
 TuneRow* r=nullptr;
 for(auto* x:g_tune_rows)if(x->mod==mod&&x->key==def->key)r=x;
 if(!r){ if((int)g_tune_rows.size()>=64){ ReleaseSRWLockExclusive(&g_tune_lock);
     plat_log("tuning row REJECTED %s/%s: 64-row cap\\n",mod,def->key); return 0; }
   r=new TuneRow(); r->mod=mod; r->key=def->key; g_tune_rows.push_back(r); }
 r->page=page; r->tab=tab; r->label=def->label; r->help=def->help?def->help:"";
 r->mn=def->min; r->mx=def->max; r->step=def->step; r->decimals=def->decimals;
 r->def=def->default_value; r->get=def->get; r->set=def->set;
 r->visible=def->visible; r->user=def->user;
 // label "Band|Row (unit)" -> band / row / unit
 std::string lab=def->label; size_t bar=lab.find('|');
 r->band=bar==std::string::npos?lab:lab.substr(0,bar);
 r->row=bar==std::string::npos?lab:lab.substr(bar+1);
 size_t lp=r->row.rfind('('), rp=r->row.rfind(')');
 if(lp!=std::string::npos&&rp==r->row.size()-1&&rp>lp){
   r->unit=r->row.substr(lp+1,rp-lp-1);
   r->row=r->row.substr(0,lp);
   while(!r->row.empty()&&r->row.back()==' ')r->row.pop_back(); }
 else r->unit="";
 r->inserted=false; r->inserted_coll=nullptr;
 ReleaseSRWLockExclusive(&g_tune_lock);
 tune_install_hooks();
 plat_log("tuning row registered %s/%s page=%s band=%s row=%s unit=%s %.4f..%.4f step %.4f\\n",
   mod,def->key,page.c_str(),r->band.c_str(),r->row.c_str(),r->unit.c_str(),
   def->min,def->max,def->step);
 return 1; }

// 5.2.2 bridge containment (FH3 repair_save/setter-drop equivalent
// via exec detour; FH4 code patching is Arxan-blocked):
// custom enum aliases WheelStyle partset slot + MotorParts column.
static bool upg_is_custom(long long v){return v>=11000000&&v<11000000+512*1000;}
static volatile LONG g_upg_repair_done=0;
static void upg_repair_save(void* self){
 if(InterlockedCompareExchange(&g_upg_repair_done,1,0)!=0)return;
 static unsigned char buf[65536];
 const char* cols[]={"Engine","Drivetrain","CarBody","Motor","Brakes","SpringDamper","AntiSwayFront","AntiSwayRear","TireCompound","RearWing","RimSizeFront","RimSizeRear","Camshaft","Valves","Displacement","PistonsCompression","FuelSystem","Ignition","Exhaust","Intake","Flywheel","Manifold","RestrictorPlate","OilCooling","SingleTurbo","TwinTurbo","QuadTurbo","SuperchargerCSC","SuperchargerDSC","Intercooler","Clutch","Transmission","Driveline","Differential","FrontBumper","RearBumper","Hood","SideSkirts","TireWidthFront","TireWidthRear","WeightReduction","ChassisStiffness","TrackSpacingFront","TrackSpacingRear","TireBrand","WheelStyle"};
 for(auto col:cols){ char q[512];
  _snprintf(q,sizeof q,"UPDATE Profile0_Career_Garage SET %s=CarId*1000 WHERE %s BETWEEN 11000000 AND 11511999",col,col);
  memset(buf,0,sizeof buf); g_orig_exec(self,buf,(void*)q,nullptr); }
 const char* qs[]={
  "UPDATE Profile0_Career_Garage SET MotorParts=-1 WHERE MotorParts BETWEEN 11000000 AND 11511999",
  "DELETE FROM Profile0_Career_PurchasedParts WHERE PartEnum<47 AND PartId BETWEEN 11000000 AND 11511999"};
 for(auto q:qs){ memset(buf,0,sizeof buf); g_orig_exec(self,buf,(void*)q,nullptr); }
 plat_log("upgrade bridge: save repair done (custom PartId in fitted columns -> stock CarId*1000, MotorParts=-1, alias PurchasedParts deleted, enum>=47 kept)\n"); }
static long long upg_parse_after(const char* s,const char* key){
 const char* p=strstr(s,key); if(!p)return -1; p+=strlen(key);
 while(*p==' '||*p=='=')p++; return strtoll(p,nullptr,10); }
// 5.2.4: shop query mentions PartEnum many times before the real
// "PartTable.PartEnum = 47" (e.g. "KeyPartEnum AS PartEnum,"),
// so first-occurrence parsing returned 0 and ensure-owned /
// fitted-rewrite NEVER ran: ini had fitted+owned, shop showed
// stock/not-owned. Scan every occurrence, take a >=47 value.
static long long upg_parse_enum(const char* s){
 for(const char* p=s;(p=strstr(p,"PartEnum"))!=nullptr;p+=8){
  const char* q=p+8; while(*q==' ')q++;
  if(*q=='='){ q++; while(*q==' ')q++;
   if(isdigit((unsigned char)*q)){ long long v=strtoll(q,nullptr,10);
    if(v>=47&&v<47+512)return v; } } }
 return -1; }
static long long upg_parse_garage(const char* s){
 for(const char* p=s;(p=strstr(p,"GarageId"))!=nullptr;p+=8){
  const char* q=p+8; while(*q==' ')q++;
  if(*q=='='){ q++; while(*q==' ')q++;
   if(isdigit((unsigned char)*q))return strtoll(q,nullptr,10); } }
 return -1; }
// Neutralize Col=<custom> assignments in a garage UPDATE, record fit.
static std::string upg_neutralize_garage(const char* s,bool& changed){
 changed=false; std::string o; long long garage=upg_parse_after(s,"WHERE Id");
 for(const char* p=s;*p;){
  if(isalpha((unsigned char)*p)||*p=='_'){ const char* a=p;
   while(isalnum((unsigned char)*p)||*p=='_')p++;
   std::string col(a,p); const char* q=p; while(*q==' ')q++;
   if(*q=='='){ const char* r=q+1; while(*r==' ')r++;
    if(isdigit((unsigned char)*r)){ long long v=strtoll(r,nullptr,10);
     if(upg_is_custom(v)){ o+=col+"="+col; changed=true;
      plat_log("upgrade bridge: neutralized %s=%lld garage=%lld (fit recorded in ini, column untouched)\n",col.c_str(),v,garage);
      if(garage>0)upg_note_fit((int)garage,v,"garage-fitted-update-neutralized");
      p=r; while(isdigit((unsigned char)*p))p++; continue; } } }
   o+=col; continue; }
  o+=*p++; }
 return o; }
// 5.2.6 owned ensure. Schema audit (gamedb_decrypted.slt,
// NewProfile_Career_PurchasedParts): five INT columns, NO
// primary key, NO unique index - plain INSERT duplicates if
// repeated, and the old INSERT..SELECT..WHERE NOT EXISTS
// silently never landed (no INSERT ever in 5.2.3 log; complex
// statements are known to no-op in game exec). Route: once
// per (garage,slot) per session, per owned stage DELETE the
// exact row then plain INSERT VALUES, logging every exec
// return. Idempotent across sessions (delete first), exactly
// one row per owned stage, never a silent compound statement.
static bool g_owned_done[512]={0}; static int g_owned_done_garage[512]={0};
static void upg_invalidate_owned(int garage,int slot){
 if(slot>=0&&slot<512&&g_owned_done_garage[slot]==garage)g_owned_done[slot]=false; }
static void upg_ensure_owned(void* self,int garage,int slot){
 if(slot<0||slot>=512||garage<=0)return;
 if(g_owned_done[slot]&&g_owned_done_garage[slot]==garage)return;
 AcquireSRWLockShared(&g_upg_lock); std::string id; int stages=0;
 for(auto* x:g_upg_slots)if(x->slot==slot){id=x->id;stages=(int)x->stages.size();}
 ReleaseSRWLockShared(&g_upg_lock); if(id.empty())return;
 int fitted; unsigned lo,hi; upg_read_car(garage,id,fitted,lo,hi);
 if(fitted<32)lo|=(1u<<fitted); else if(fitted<64)hi|=(1u<<(fitted-32));
 static unsigned char buf[65536];
 int inserted=0;
 for(int st=0;st<stages;st++){ bool owned=st<32?(lo>>st&1):(hi>>(st-32)&1);
  if(!owned)continue; char q[512];
  _snprintf(q,sizeof q,"DELETE FROM Profile0_Career_PurchasedParts WHERE GarageId=%d AND PartEnum=%d AND PartId=%d",
   garage,47+slot,11000000+slot*1000+st);
  memset(buf,0,sizeof buf); uint64_t rd=g_orig_exec(self,buf,(void*)q,nullptr);
  _snprintf(q,sizeof q,"INSERT INTO Profile0_Career_PurchasedParts (GarageId,PartEnum,PartId,ManufacturerId,PricePaid) VALUES (%d,%d,%d,-1,0)",
   garage,47+slot,11000000+slot*1000+st);
  memset(buf,0,sizeof buf); uint64_t ri=g_orig_exec(self,buf,(void*)q,nullptr);
  plat_log("upgrade bridge: ensure owned %s garage=%d slot=%d stage=%d partid=%d delete_ret=%llu insert_ret=%llu\n",
   id.c_str(),garage,slot,st,11000000+slot*1000+st,
   (unsigned long long)rd,(unsigned long long)ri);
  inserted++; }
 g_owned_done[slot]=true; g_owned_done_garage[slot]=garage;
 plat_log("upgrade bridge: ensure owned done %s garage=%d slot=%d fitted=%d owned=%08X%08X rows=%d (session-once, DELETE+INSERT)\n",
  id.c_str(),garage,slot,fitted,hi,lo,inserted); }
// 5.2.6 active garage: set from ANY Career_Garage Id=/GarageId=
// SQL, not only shop/fit paths (airride stage diag proved the
// mod-side trigger saw speed but applies=0 while garage was
// unknown/stale). On first-known/change, fire on_stage for
// every registered slot with its ini fitted stage.
static void upg_set_active_garage(int garage,const char* via){
 if(garage<=0)return;
 LONG prev=InterlockedExchange(&g_upg_active_garage,(LONG)garage);
 if(prev==garage)return;
 plat_log("upgrade bridge: active garage %ld -> %d via %s\n",(long)prev,garage,via);
 struct Fire{std::string id;int slot;FH4UpgradeStageFn cb;void* user;};
 std::vector<Fire> fires;
 AcquireSRWLockShared(&g_upg_lock);
 for(auto* x:g_upg_slots)fires.push_back({x->id,x->slot,x->on_stage,x->user});
 ReleaseSRWLockShared(&g_upg_lock);
 { static bool fired_init=false;
   if(!fired_init){ for(int i=0;i<512;i++)g_upg_fired_stage[i]=-1; fired_init=true; } }
 for(auto&f:fires){ int fitted; unsigned lo,hi;
   upg_read_car(garage,f.id,fitted,lo,hi);
   g_upg_fired_garage[f.slot]=garage; g_upg_fired_stage[f.slot]=fitted;
   plat_log("upgrade bridge: on_stage fire (garage %s) slot=%d %s garage=%d stage=%d\n",
     prev==0?"first-known":"change",f.slot,f.id.c_str(),garage,fitted);
   if(f.cb)f.cb(f.user,garage,fitted); } }
static uint64_t exec_detour(void* self, void* out, void* sql, void* r9) {
    std::vector<std::string> todo;
    EnterCriticalSection(&g_sql_lock);
    todo.swap(g_sql_queue);
    LeaveCriticalSection(&g_sql_lock);
    if(!todo.empty()){ set_stage("platform","sql-batch-start");
      ULONGLONG t0=GetTickCount64(); static unsigned char buf[65536];
      auto run=[&](const char* q){ memset(buf,0,sizeof(buf)); return g_orig_exec(self,buf,(void*)q,nullptr); };
      // 4.3.1: NO transaction wrapper and NO recursive CTE. 4.3.0 batch
      // logged 0ms and spacers vanished (display rows deleted, CTE inserts
      // no-op in game exec). Individual statements like proven 4.1.0.
      int idx=0;
      for (auto& q : todo) { ULONGLONG s0=GetTickCount64(); uint64_t r=run(q.c_str()); idx++;
        plat_log("SQL %d/%zu %llums %.100s -> %llu\n", idx, todo.size(),
          (unsigned long long)(GetTickCount64()-s0), q.c_str(), (unsigned long long)r); }
      plat_log("sql-batch: %zu statements in %llums (individual, no transaction)\n", todo.size(), (unsigned long long)(GetTickCount64()-t0));
      set_stage("platform","sql-batch-end idle"); }
    // 4.3.4 exec tracing: sample game SQL during load + gap detection.
    { static volatile LONG64 last_tick=0; static char last_sql[201]="";
      ULONGLONG now=GetTickCount64();
      char cur[201]=""; if(sql && !IsBadReadPtr(sql,1)) _snprintf(cur,sizeof cur,"%.200s",(const char*)sql);
      LONG64 n=InterlockedIncrement64(&g_exec_count);
      if(last_tick && now-(ULONGLONG)last_tick>2000)
        plat_log("EXEC-GAP %llums before exec #%lld, last SQL: %s | next SQL: %s\n",
          (unsigned long long)(now-(ULONGLONG)last_tick),(long long)n,last_sql,cur);
      if(n<=300) plat_log("EXEC #%lld %.200s\n",(long long)n,cur);
      _snprintf(last_sql,sizeof last_sql,"%s",cur); last_tick=(LONG64)now; }
    // 5.1.8: full SQL for purchase/persistence statements, so the
    // log proves exactly what the game writes on buy/fit/save
    // (spacer persistence audit). Everything else stays sampled.
    if(sql&&!IsBadReadPtr(sql,1)){
      const char* s=(const char*)sql;
      if(sql_contains(s,"PurchasedParts")||sql_contains(s,"TrackSpacing")||
         (sql_contains(s,"Career_Garage")&&sql_contains(s,"SET"))||
         sql_contains(s,"INSERT INTO Profile")||
         sql_contains(s,"CREATE VIEW")) // 5.2.6: no BEGIN/COMMIT EXEC-FULL (per-transaction file I/O while driving)
        plat_log("EXEC-FULL %.2000s\n",s);
      // Deferred spacer remap (profile attached proof), before
      // the triggering statement runs. Our remap statements call
      // g_orig_exec directly, so they never re-enter here.
      // 5.2.6: active garage from any Career_Garage Id=/GarageId=
      // SQL (not CREATE/INSERT: no concrete current car there).
      if(sql_contains(s,"Career_Garage")&&!sql_contains(s,"CREATE")&&
         !sql_contains(s,"INSERT INTO")){
        long long g=upg_parse_after(s,"WHERE Id");
        if(g<=0)g=upg_parse_garage(s);
        if(g>0)upg_set_active_garage((int)g,"career-garage-sql"); }
      if(sql_contains(s,"Career_Garage")){ spacer_id_remap(self,s); upg_repair_save(self); }
      // 5.1.9 upgrade bridge: append custom-slot UNIONs to the
      // per-car View_UpgradeParts creation (compiled UNION list
      // never emits enum 47+), and note purchase/fit SQL naming
      // a custom PartId. Forwarded unchanged otherwise.
      // 5.2.2 crash fix: substring match also hit CREATE VIEW
      // View_UpgradeTypes (its JOIN mentions View_UpgradeParts),
      // appending part UNIONs corrupted that view -> empty Engine
      // list, B crash on null selection (rva 0x1FD4C44). Match
      // only the parts view definition itself.
      if(sql_contains(s,"CREATE VIEW")&&
         (sql_contains(s,"View_UpgradeParts AS")||
          sql_contains(s,"View_UpgradePartsAS"))&&
         !sql_contains(s,"View_UpgradeTypes")){
        std::string unions=upg_view_unions();
        if(!unions.empty()){
          static unsigned char vbuf[65536]; memset(vbuf,0,sizeof vbuf);
          g_orig_exec(self,vbuf,(void*)"CREATE TABLE IF NOT EXISTS List_UpgradeMod (Id INTEGER PRIMARY KEY, Ordinal INT, Slot INT, Level INT, IsStock INT, Price INT)",nullptr);
          std::string mod=s; size_t semi=mod.find_last_not_of(" \t\r\n;");
          mod=mod.substr(0,semi+1)+unions;
          plat_log("upgrade bridge: View_UpgradeParts append %zu chars of custom UNIONs\n",unions.size());
          return g_orig_exec(self,out,(void*)mod.c_str(),r9);
        }
      }
      if(sql_contains(s,"INSERT INTO")&&sql_contains(s,"Career_PurchasedParts")){
        long long garage=-1,en=-1,partid=-1,manu=-1,paid=-1;
        const char* v=strstr(s,"VALUES");
        if(v&&sscanf(v,"VALUES (%lld, %lld, %lld, %lld, %lld)",&garage,&en,&partid,&manu,&paid)==5&&en>=47){
          plat_log("upgrade bridge: purchase INSERT garage=%lld enum=%lld partid=%lld price_paid=%lld\n",garage,en,partid,paid);
          upg_note_fit((int)garage,partid,"purchasedparts-insert");
        }
      }
      if(sql_contains(s,"Career_Garage")&&sql_contains(s,"SET")&&!sql_contains(s,"MotorParts=MotorParts")){
        bool changed=false; std::string mod=upg_neutralize_garage(s,changed);
        if(changed) return g_orig_exec(self,out,(void*)mod.c_str(),r9);
      }
      // Shop part-list: fitted comparison reads WheelStyle slot
      // (cross-talk between slots). Rewrite custom literals to this
      // enum's ini fitted PartId; ensure owned rows exist first.
      if(sql_contains(s,"InBasket")&&sql_contains(s,"PartEnum")){
        long long en=upg_parse_enum(s);
        // 5.2.12: stamp shop presence on ANY upgrade-shop part
        // query, not only custom enums: GetGameState uses it to
        // tell a real shop (ctx=3) from free-roam stationary,
        // where the preview object also ticks (see below).
        InterlockedExchange64(&g_shop_tick,(LONG64)GetTickCount64());
        if(en>=47&&en<47+512){ int slot=(int)en-47; InterlockedIncrement(&g_ui_event_seq);
          long long garage=upg_parse_garage(s);
          if(garage>0){ upg_set_active_garage((int)garage,"shop-query");
            upg_ensure_owned(self,(int)garage,slot); }
          AcquireSRWLockShared(&g_upg_lock); std::string id;
          for(auto* x:g_upg_slots)if(x->slot==slot)id=x->id;
          ReleaseSRWLockShared(&g_upg_lock);
          if(!id.empty()&&garage>0){ int fitted; unsigned lo,hi;
            upg_read_car((int)garage,id,fitted,lo,hi);
            long long fitid=11000000LL+slot*1000+fitted;
            // Targeted: only "PartTable.PartId = <literal>" (the
            // fitted CASE), never basket IN-list literals.
            std::string mod=s; bool changed=false;
            for(size_t pos=0;(pos=mod.find("PartTable.PartId",pos))!=std::string::npos;){
             size_t q=pos+16; while(q<mod.size()&&mod[q]==' ')q++;
             if(q<mod.size()&&mod[q]=='='){ q++; while(q<mod.size()&&mod[q]==' ')q++;
              // 5.2.6: fitted literal can be -1 (enum47 marker=-1,
              // rewrite=0 in 5.2.3 log: digit check missed the
              // sign). Accept any signed literal.
              size_t e=q; if(e<mod.size()&&(mod[e]=='-'||mod[e]=='+'))e++;
              size_t d0=e; while(e<mod.size()&&isdigit((unsigned char)mod[e]))e++;
              if(e>d0){ long long v=strtoll(mod.c_str()+q,nullptr,10);
               // 5.2.4b: fitted literal is the vanilla WheelStyle
               // partset id (stock), NOT a custom PartId, so the
               // old custom-only check never rewrote: stock (and
               // any fitted stage) showed owned, never installed.
               if(v!=fitid){ char b[32];
                 _snprintf(b,sizeof b,"%lld",fitid);
                 mod.replace(q,e-q,b); changed=true; } } }
             pos+=16; }
            plat_log("upgrade bridge: shop query enum=%lld garage=%lld fitted_stage=%d owned=%08X%08X fitted_id=%lld rewrite=%d\n",
              en,garage,fitted,hi,lo,fitid,changed?1:0);
            { static bool fired_init=false; if(!fired_init){ for(int i=0;i<512;i++)g_upg_fired_stage[i]=-1; fired_init=true; }
              if(g_upg_fired_garage[slot]!=(int)garage||g_upg_fired_stage[slot]!=fitted){
               g_upg_fired_garage[slot]=(int)garage; g_upg_fired_stage[slot]=fitted;
               AcquireSRWLockShared(&g_upg_lock); FH4UpgradeStageFn cb=nullptr; void* user=nullptr;
               for(auto* x:g_upg_slots)if(x->slot==slot){cb=x->on_stage;user=x->user;}
               ReleaseSRWLockShared(&g_upg_lock);
               plat_log("upgrade bridge: on_stage fire (shop confirm) slot=%d garage=%lld stage=%d\n",slot,garage,fitted);
               if(cb)cb(user,(int)garage,fitted); } }
            if(changed) return g_orig_exec(self,out,(void*)mod.c_str(),r9); }
        }
      }
    }
    return g_orig_exec(self, out, sql, r9);
}
extern "C" __declspec(dllexport) void FH4PlatformAddSql(const char* sql) {
    EnterCriticalSection(&g_sql_lock);
    g_sql_queue.push_back(sql);
    LeaveCriticalSection(&g_sql_lock);
}
static void install_sql_service() { set_stage("platform","install-sql-service-start");
    InitializeCriticalSection(&g_sql_lock);
    unsigned char* base = (unsigned char*)GetModuleHandleW(nullptr);
    void** global = (void**)(base + 0x7F7C7C0);
    for (int i = 0; i < 240 && !*global; i++) Sleep(500);
    if (!*global) { plat_log("add_sql: CDatabase global never appeared\n"); return; }
    void* obj = *global;
    void** vtable = *(void***)obj;
    g_orig_exec = (ExecFn)vtable[9];
    void** copy = (void**)VirtualAlloc(nullptr, 64 * sizeof(void*),
                                       MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    memcpy(copy, vtable, 64 * sizeof(void*));
    copy[9] = (void*)exec_detour;
    InterlockedExchangePointer((void* volatile*)obj, copy);
    set_stage("platform","install-sql-service-hooked");
    plat_log("add_sql service installed (orig exec %p)\n", (void*)g_orig_exec);
    // Run any fh4-mods\*.sql files.
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g_mods_dir + L"\\*.sql").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            FILE* f = _wfopen((g_mods_dir + L"\\" + fd.cFileName).c_str(), L"rb");
            if (!f) continue;
            std::string content; char chunk[4096]; size_t n;
            while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) content.append(chunk, n);
            fclose(f);
            // split on ';'
            size_t pos = 0;
            while (pos < content.size()) {
                size_t semi = content.find(';', pos);
                std::string stmt = content.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos);
                size_t a = stmt.find_first_not_of(" \t\r\n");
                if (a != std::string::npos) FH4PlatformAddSql(stmt.substr(a).c_str());
                if (semi == std::string::npos) break;
                pos = semi + 1;
            }
            plat_log("add_sql: queued statements from %ls\n", fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}


// ---- Mod API (0.6.0): register / log / settings / hotkeys ----
struct ModInfo { std::string name, version, author, desc, repo; };
static std::vector<ModInfo> g_mods_registered;
extern "C" __declspec(dllexport) void FH4PlatformRegister(const char* name, const char* version) {
    g_mods_registered.push_back({name, version});
    plat_log("mod registered: %s %s\n", name, version);
}
extern "C" __declspec(dllexport) void FH4PlatformRegisterEx(const char* name,const char* version,
    const char* author,const char* description,const char* repo){
    g_mods_registered.push_back({name,version,author?author:"",description?description:"",repo?repo:""});
    plat_log("mod registered: %s %s by %s repo=%s\n",name,version,author?author:"",repo?repo:"");
}
// Setting rows / commands / interfaces (5.1.3). Values persist in
// mods.ini [settings] <mod>_<key>; page rendering is declared in
// mods.ini [rows] (XAML generates before mods load).
struct SettingRow{std::string mod,key,label;int type,def,min_v,max_v;void(*cb)(const char*,int);};
static std::vector<SettingRow> g_setting_rows;
static SettingRow* find_row(const char* mod,const char* key){
 for(auto&r:g_setting_rows)if(r.mod==mod&&r.key==key)return &r; return nullptr; }
static int row_clamp(SettingRow* r,int v){
 if(r&&(r->type==1||r->type==2)){ if(v<r->min_v)v=r->min_v; if(v>r->max_v)v=r->max_v; }
 if(r&&r->type==0)v=v?1:0; return v; }
extern "C" __declspec(dllexport) int FH4PlatformIniInt(const char* file,const char* section,const char* key,int def);
extern "C" __declspec(dllexport) void FH4PlatformIniSetInt(const char* file,const char* section,const char* key,int v);
extern "C" __declspec(dllexport) void FH4PlatformAddSettingRow(const char* mod,const char* key,
    const char* label,int type,int def,int min_v,int max_v,void(*cb)(const char*,int)){
 if(SettingRow* dup=find_row(mod,key)){ dup->cb=cb;
   plat_log("setting row re-registered, callback restored: %s/%s\n",mod,key); return; }
 g_setting_rows.push_back({mod,key,label?label:key,type,def,min_v,max_v,cb});
 std::string full=std::string(mod)+"_"+key;
 int cur=FH4PlatformIniInt("mods.ini","settings",full.c_str(),def);
 plat_log("setting row registered: %s/%s label=%s type=%d def=%d range=%d..%d value=%d\n",
   mod,key,label?label:key,type,def,min_v,max_v,cur);
}
extern "C" __declspec(dllexport) int FH4PlatformSettingValue(const char* mod,const char* key){
 SettingRow* r=find_row(mod,key); std::string full=std::string(mod)+"_"+key;
 return FH4PlatformIniInt("mods.ini","settings",full.c_str(),r?r->def:0); }
extern "C" __declspec(dllexport) void FH4PlatformSetSettingValue(const char* mod,const char* key,int v){
 SettingRow* r=find_row(mod,key); v=row_clamp(r,v);
 std::string full=std::string(mod)+"_"+key;
 FH4PlatformIniSetInt("mods.ini","settings",full.c_str(),v);
 plat_log("setting value set: %s/%s=%d\n",mod,key,v);
 if(r&&r->cb)r->cb(key,v); }
static std::map<std::string,void(*)()> g_commands;
extern "C" __declspec(dllexport) void FH4PlatformRegisterCommand(const char* name,void(*cb)()){
 g_commands[name]=cb; plat_log("command registered: %s\n",name); }
extern "C" __declspec(dllexport) int FH4PlatformRunCommand(const char* name){
 auto it=g_commands.find(name);
 if(it==g_commands.end()||!it->second){ plat_log("command NOT FOUND: %s\n",name); return 0; }
 plat_log("command run: %s\n",name); it->second(); return 1; }
static std::map<std::string,void*> g_interfaces;
extern "C" __declspec(dllexport) void FH4PlatformPublishInterface(const char* name,void* iface){
 g_interfaces[name]=iface; plat_log("interface published: %s %p\n",name,iface); }
extern "C" __declspec(dllexport) void* FH4PlatformGetInterface(const char* name){
 auto it=g_interfaces.find(name);
 plat_log("interface get: %s -> %p\n",name,it==g_interfaces.end()?nullptr:it->second);
 return it==g_interfaces.end()?nullptr:it->second; }
// Notify a registered row callback after a Mods-page write.
static void notify_row_write(const std::string& section,const std::string& key,int val){
 for(auto&r:g_setting_rows){
   std::string full=r.mod+"_"+r.key;
   if((section=="settings"&&key==full)||(section==r.mod&&key==r.key)){
     plat_log("setting row page-write notify: %s/%s=%d\n",r.mod.c_str(),r.key.c_str(),val);
     if(r.cb)r.cb(r.key.c_str(),val); return; } } }
static std::string g_session_id;
static volatile LONG g_mods_loaded=0;
extern "C" __declspec(dllexport) const char* FH4PlatformSessionId(){ return g_session_id.c_str(); }
extern "C" __declspec(dllexport) const char* FH4PlatformSessionLogPath(){
 static std::string p; if(p.empty()){ char b[MAX_PATH];
  WideCharToMultiByte(CP_UTF8,0,(g_mods_dir+L"\\platform.log").c_str(),-1,b,MAX_PATH,nullptr,nullptr); p=b; }
 return p.c_str(); }
extern "C" __declspec(dllexport) int FH4PlatformWaitForMods(int timeout_ms){
 ULONGLONG t0=GetTickCount64();
 while(!g_mods_loaded){ if(timeout_ms>=0&&(long long)(GetTickCount64()-t0)>=timeout_ms)return 0; Sleep(10); }
 return 1; }
extern "C" __declspec(dllexport) const char* FH4PlatformModVersion(const char* name){
 for(auto&m:g_mods_registered) if(_stricmp(m.name.c_str(),name)==0) return m.version.c_str(); return ""; }
// ---- 5.1.9 FH3 parity plumbing (docs/fh3-parity.md) ----
static volatile LONG g_is_reloading=0;
extern "C" __declspec(dllexport) int FH4PlatformIsReloading(){ return g_is_reloading; }
extern "C" __declspec(dllexport) const char* FH4PlatformGameDir(){
 static std::string p; if(p.empty()){ char b[MAX_PATH];
  WideCharToMultiByte(CP_UTF8,0,g_dir.c_str(),-1,b,MAX_PATH,nullptr,nullptr); p=b; }
 return p.c_str(); }
extern "C" __declspec(dllexport) void* FH4PlatformWaitForGame(int timeout_ms){
 ULONGLONG t0=GetTickCount64();
 for(;;){ void* base=GetModuleHandleW(nullptr);
   if(base)return base;
   if(timeout_ms>=0&&(long long)(GetTickCount64()-t0)>=timeout_ms)return nullptr;
   Sleep(10); } }
extern "C" __declspec(dllexport) void* FH4PlatformWaitForCode(int timeout_ms){
 // FH4 has no code patching to wait for; waits until HUD
 // descriptors are initialized (Units getter filled), the
 // earliest point descriptor swaps are safe.
 ULONGLONG t0=GetTickCount64();
 for(;;){ unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
   if(base&&*(void**)(base+0x7F0DF70+0x40))return base;
   if(timeout_ms>=0&&(long long)(GetTickCount64()-t0)>=timeout_ms)return nullptr;
   Sleep(10); } }
struct IfaceRec{void* iface; unsigned version; std::string owner;};
static std::map<std::string,IfaceRec> g_ifaces_ex;
extern "C" __declspec(dllexport) int FH4PlatformPublishInterfaceEx(const char* mod,const char* name,unsigned version,void* iface){
 auto it=g_ifaces_ex.find(name);
 if(it!=g_ifaces_ex.end()&&it->second.owner!=mod&&iface){
   plat_log("interface publish REFUSED %s owned by %s, %s cannot take it\\n",name,it->second.owner.c_str(),mod);
   return 0; }
 if(!iface){ g_ifaces_ex.erase(name); g_interfaces.erase(name);
   plat_log("interface withdrawn: %s by %s\\n",name,mod); return 1; }
 g_ifaces_ex[name]={iface,version,mod}; g_interfaces[name]=iface;
 plat_log("interface published ex: %s v%u by %s %p\\n",name,version,mod,iface); return 1; }
extern "C" __declspec(dllexport) void* FH4PlatformGetInterfaceEx(const char* name,unsigned min_version){
 auto it=g_ifaces_ex.find(name);
 if(it==g_ifaces_ex.end()){ plat_log("interface get ex: %s NOT FOUND\\n",name); return nullptr; }
 if(it->second.version<min_version){
   plat_log("interface get ex: %s v%u < required v%u, refused\\n",name,it->second.version,min_version);
   return nullptr; }
 return it->second.iface; }
typedef void (*FH4CommandFn)(void* user,const char* name,const char* args,char* reply,unsigned reply_size);
struct CmdEx{std::string mod,help; FH4CommandFn fn; void* user;};
static std::map<std::string,CmdEx> g_commands_ex;
extern "C" __declspec(dllexport) int FH4PlatformRegisterCommandEx(const char* mod,const char* name,const char* help,FH4CommandFn fn,void* user){
 if(!mod||!name||!fn){ plat_log("command ex REJECTED mod=%s name=%s\\n",mod?mod:"(null)",name?name:"(null)"); return 0; }
 std::string full=std::string(mod)+" "+name;
 g_commands_ex[full]={mod,help?help:"",fn,user};
 plat_log("command registered ex: '%s' help=%s\\n",full.c_str(),help?help:""); return 1; }
extern "C" __declspec(dllexport) int FH4PlatformRunCommandEx(const char* line,char* reply,unsigned reply_size){
 if(reply&&reply_size)reply[0]=0;
 if(!line)return 0;
 std::string s=line;
 if(s=="list"){ std::string o="commands:";
   for(auto&kv:g_commands)o+=" "+kv.first;
   for(auto&kv:g_commands_ex)o+=" ["+kv.first+"] "+kv.second.help+";";
   if(reply&&reply_size)_snprintf(reply,reply_size,"%s",o.c_str());
   return 1; }
 // longest registered "mod name" prefix match, rest = args
 std::string best; CmdEx* found=nullptr;
 for(auto&kv:g_commands_ex)
   if(s.rfind(kv.first,0)==0&&kv.first.size()>best.size()){ best=kv.first; found=&kv.second; }
 if(found){
   std::string args=s.size()>best.size()?s.substr(best.size()):"";
   while(!args.empty()&&args[0]==' ')args.erase(0,1);
   char local[4096]={0};
   found->fn(found->user,best.c_str(),args.c_str(),local,sizeof local);
   if(reply&&reply_size)_snprintf(reply,reply_size,"%s",local[0]?local:"ok");
   plat_log("command ex run: '%s' args='%s' reply='%.200s'\\n",best.c_str(),args.c_str(),local);
   return 1; }
 if(FH4PlatformRunCommand(line)){ if(reply&&reply_size)_snprintf(reply,reply_size,"ok"); return 1; }
 if(reply&&reply_size)_snprintf(reply,reply_size,"error: unknown command");
 plat_log("command ex NOT FOUND: %s\\n",line); return 0; }
struct PadChord{std::string mod,key,label; unsigned chord; void(*cb)(void*); void* user; bool down;};
static std::vector<PadChord> g_pad_chords;
extern "C" __declspec(dllexport) int FH4PlatformPadChord(const char* mod,const char* key,const char* label,unsigned chord,void(*cb)(void*),void* user){
 if(!mod||!key||!chord||!cb){ plat_log("pad chord REJECTED mod=%s key=%s chord=0x%X\\n",mod?mod:"(null)",key?key:"(null)",chord); return 0; }
 for(auto&c:g_pad_chords)if(c.mod==mod&&c.key==key){
   c.label=label?label:key; c.chord=chord; c.cb=cb; c.user=user; c.down=false;
   plat_log("pad chord re-registered %s/%s chord=0x%X\\n",mod,key,chord); return 1; }
 g_pad_chords.push_back({mod,key,label?label:key,chord,cb,user,false});
 plat_log("pad chord registered %s/%s label=%s chord=0x%X\\n",mod,key,label?label:key,chord); return 1; }
extern "C" __declspec(dllexport) int FH4PlatformSetNotice(const char* mod,const char* utf8_lines){
 if(!mod||!utf8_lines)return 0;
 std::wstring dir=g_mods_dir+L"\\notices"; CreateDirectoryW(dir.c_str(),nullptr);
 std::wstring path=dir+L"\\"+std::wstring(mod,mod+strlen(mod))+L".txt";
 FILE* f=_wfopen(path.c_str(),L"w"); if(!f)return 0;
 fprintf(f,"%s\\n",utf8_lines); fclose(f);
 plat_log("notice stored: %s (%zu chars, fh4-mods/notices/%s.txt)\\n",mod,strlen(utf8_lines),mod);
 return 1; }
extern "C" __declspec(dllexport) const char* FH4PlatformSessionLogPathEx(const char* mod,const char* folder,int keep){
 static std::string p;
 std::wstring dir=g_mods_dir+L"\\"+std::wstring(folder,folder+strlen(folder))+L"\\logs";
 CreateDirectoryW((g_mods_dir+L"\\"+std::wstring(folder,folder+strlen(folder))).c_str(),nullptr);
 CreateDirectoryW(dir.c_str(),nullptr);
 std::wstring path=dir+L"\\"+std::wstring(mod,mod+strlen(mod))+L"-"+
   std::wstring(g_session_id.begin(),g_session_id.end())+L".log";
 char b[MAX_PATH]; WideCharToMultiByte(CP_UTF8,0,path.c_str(),-1,b,MAX_PATH,nullptr,nullptr); p=b;
 plat_log("session log path ex: %s keep=%d (prune is caller's, path only)\\n",p.c_str(),keep);
 return p.c_str(); }
extern "C" __declspec(dllexport) int FH4PlatformOpenUrl(const char* url){
 if(!url||(strncmp(url,"https://",8)&&strncmp(url,"http://",7))){
   plat_log("open url REJECTED (http/https only): %s\\n",url?url:"(null)"); return 0; }
 std::wstring w(url,url+strlen(url));
 HINSTANCE r=ShellExecuteW(nullptr,L"open",w.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
 plat_log("open url %s -> %p\\n",url,(void*)r);
 return (INT_PTR)r>32; }
static std::map<std::string,std::string> g_file_owners;
extern "C" __declspec(dllexport) int FH4PlatformSetFile(const char* owner,const char* rel_path,
    const void* data,unsigned len){
 auto it=g_file_owners.find(rel_path);
 if(it!=g_file_owners.end()&&it->second!=owner){
   plat_log("set_file CONFLICT %s owned by %s, refused for %s\n",rel_path,it->second.c_str(),owner);
   return 0; }
 std::wstring rel(rel_path,rel_path+strlen(rel_path));
 std::wstring path=g_dir+L"\\mediapc\\"+rel;
 if(it==g_file_owners.end()&&GetFileAttributesW(path.c_str())!=INVALID_FILE_ATTRIBUTES){
   std::wstring bak=path+L".bak";
   if(GetFileAttributesW(bak.c_str())==INVALID_FILE_ATTRIBUTES){
     CopyFileW(path.c_str(),bak.c_str(),FALSE);
     plat_log("set_file preserved hand-placed %s as .bak\n",rel_path); } }
 g_file_owners[rel_path]=owner;
 FH4PlatformWriteMediapc(rel_path,data,len);
 plat_log("set_file %s owner=%s %u bytes\n",rel_path,owner,len);
 return 1; }
extern "C" __declspec(dllexport) int FH4PlatformClearFile(const char* owner,const char* rel_path){
 auto it=g_file_owners.find(rel_path);
 if(it==g_file_owners.end()||it->second!=owner){
   plat_log("clear_file refused %s for %s (owner %s)\n",rel_path,owner,
     it==g_file_owners.end()?"none":it->second.c_str()); return 0; }
 std::wstring rel(rel_path,rel_path+strlen(rel_path));
 DeleteFileW((g_dir+L"\\mediapc\\"+rel).c_str());
 g_file_owners.erase(it);
 plat_log("clear_file %s owner=%s deleted\n",rel_path,owner);
 return 1; }
static std::map<std::string,std::string> g_strings;
extern "C" __declspec(dllexport) void FH4PlatformAddString(const char* key,const char* text){
 g_strings[key]=text?text:""; plat_log("string registered: %s\n",key); }
extern "C" __declspec(dllexport) const char* FH4PlatformGetString(const char* key){
 auto it=g_strings.find(key); return it==g_strings.end()?"":it->second.c_str(); }
// 5.1.9 conversion intercept: unit-system table data patch.
// Table *(0x8003120), 35 categories/system, stride 20, specific
// id at +12, label hash at +16. Categories speed 14 power 16
// torque 17. Specific ids/hashes audit-proven (PS native id 28).
// Row value 0 = Default (restore originals), else write chosen
// specific+hash into systems 0/1/2. Watchdog re-asserts if the
// table pointer changes or entries revert. Covers speedometer
// value+dial, garage power/torque NumUnitConverter readouts.
static void apply_unit_table(const char* why){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 unsigned char* table=*(unsigned char**)(base+0x8003120);
 if(!table||IsBadReadPtr(table,3*35*20)){
   static volatile LONG warned=0;
   if(InterlockedExchange(&warned,1)==0)
     plat_log("unit table: not ready yet (%s), watchdog will apply\\n",why);
   return; }
 struct Cat{int cat; const char* key; int ids[4]; unsigned hashes[4];};
 static const Cat cats[3]={
  {14,"modscommand_speedunits",{0,23,22,0},{0,0xA50E931Au,0xF21228CBu,0}},
  {16,"modscommand_powerunits",{0,25,27,28},{0,0x61FC1768u,0x745BBD2Au,0xC7694BE2u}},
  {17,"modscommand_torqueunits",{0,30,29,0},{0,0x10278303u,0xEB88A6F9u,0}}};
 static int orig_id[3][3]; static unsigned orig_hash[3][3];
 static unsigned char* orig_table=nullptr;
 if(orig_table!=table){ orig_table=table;
   for(int c=0;c<3;c++)for(int sys=0;sys<3;sys++){
     unsigned char* e=table+(sys*35+cats[c].cat)*20;
     orig_id[c][sys]=*(int*)(e+12); orig_hash[c][sys]=*(unsigned*)(e+16); }
   plat_log("unit table: captured originals table=%p speed=%d/%d/%d power=%d/%d/%d torque=%d/%d/%d\\n",
     table,orig_id[0][0],orig_id[0][1],orig_id[0][2],orig_id[1][0],orig_id[1][1],orig_id[1][2],
     orig_id[2][0],orig_id[2][1],orig_id[2][2]); }
 for(int c=0;c<3;c++){
   int v=FH4PlatformIniInt("mods.ini","settings",cats[c].key,0);
   if(v<0)v=0; if(v>3)v=3;
   for(int sys=0;sys<3;sys++){
     unsigned char* e=table+(sys*35+cats[c].cat)*20;
     int want_id=v==0?orig_id[c][sys]:cats[c].ids[v];
     unsigned want_hash=v==0?orig_hash[c][sys]:cats[c].hashes[v];
     if(*(int*)(e+12)!=want_id||*(unsigned*)(e+16)!=want_hash){
       plat_log("unit table: %s cat=%d sys=%d specific %d->%d hash %08X->%08X (%s)\\n",
         cats[c].key,cats[c].cat,sys,*(int*)(e+12),want_id,*(unsigned*)(e+16),want_hash,why);
       *(int*)(e+12)=want_id; *(unsigned*)(e+16)=want_hash; } } }
}
static DWORD WINAPI unit_table_thread(LPVOID){
 for(;;){ apply_unit_table("watchdog"); Sleep(500); } }
extern "C" __declspec(dllexport) int FH4PlatformPowerUnit(){
 return FH4PlatformIniInt("mods.ini","settings","modscommand_powerunits",0); }
extern "C" __declspec(dllexport) void FH4PlatformSetPowerUnit(int unit){
 if(unit<0)unit=0; if(unit>3)unit=3;
 FH4PlatformIniSetInt("mods.ini","settings","modscommand_powerunits",unit);
 plat_log("power unit set: %d (0 Default 1 hp 2 kW 3 PS)\n",unit); apply_unit_table("power setter"); }
extern "C" __declspec(dllexport) double FH4PlatformConvertPower(double hp){
 int u=FH4PlatformPowerUnit();
 return u==2?hp*0.745699872:u==3?hp*1.013869665:hp; }
// 5.1.9: speed/torque units beside power, all three as native rows
// in HUD & Gameplay under Units (own descriptors cloned from Units,
// prepended to the HUD owner list; mediapc A_HUDOptions override
// adds the rows). Storage mods.ini [settings].
extern "C" __declspec(dllexport) int FH4PlatformSpeedUnit(){
 return FH4PlatformIniInt("mods.ini","settings","modscommand_speedunits",0); }
extern "C" __declspec(dllexport) void FH4PlatformSetSpeedUnit(int unit){
 if(unit<0)unit=0; if(unit>2)unit=2;
 FH4PlatformIniSetInt("mods.ini","settings","modscommand_speedunits",unit);
 plat_log("speed unit set: %d (0 Default 1 km/h 2 mph)\n",unit); apply_unit_table("speed setter"); }
extern "C" __declspec(dllexport) double FH4PlatformConvertSpeed(double kmh){
 return FH4PlatformSpeedUnit()==2?kmh*0.621371192:kmh; }
extern "C" __declspec(dllexport) int FH4PlatformTorqueUnit(){
 return FH4PlatformIniInt("mods.ini","settings","modscommand_torqueunits",0); }
extern "C" __declspec(dllexport) void FH4PlatformSetTorqueUnit(int unit){
 if(unit<0)unit=0; if(unit>2)unit=2;
 FH4PlatformIniSetInt("mods.ini","settings","modscommand_torqueunits",unit);
 plat_log("torque unit set: %d (0 Default 1 Nm 2 lb-ft)\n",unit); apply_unit_table("torque setter"); }
extern "C" __declspec(dllexport) double FH4PlatformConvertTorque(double nm){
 return FH4PlatformTorqueUnit()==2?nm*0.737562149:nm; }
struct UnitDesc{ unsigned char bytes[0x80]; const char* name; const char* key; int maxv; };
static UnitDesc g_unit_descs[3]={
 {{},"SpeedUnit","modscommand_speedunits",2},
 {{},"PowerUnit","modscommand_powerunits",3},
 {{},"TorqueUnit","modscommand_torqueunits",2}};
// Unit option labels, vanilla route. 5.1.9 bound ItemsSource to a
// literal <local:ArrayList> of System:String; rows switched (setter
// cycled) but the label stayed empty: the vanilla Spinner template
// renders Text={Binding SelectedItem} with no converter, and vanilla
// option items are not plain strings but 0x58-byte option-item
// objects (ctor 0x1877460, index +0x48, boxed string +0x50) inside
// 0x50-byte collections. So Speed/Power/TorqueUnitOptions are own
// descriptors cloned from UnitsOptions (0x7F0EC70, collection type
// +0x60=0x8081A60) whose getters return code-built collections
// mimicking the vanilla Units collection (ctor 0x1C55BD0, built by
// the HUD DataSource ctor 0x1C57640 at DS+0x90):
//   alloc 0x50 via 0x3B2B1F0(size,heap=0x3B5EF40()), memset 0x50,
//   base ctor 0x16A3B90 (refcount +8 = 1, inner list at +0x48),
//   Units vtables at +0/+0x28/+0x30/+0x38/+0x40,
//   items via FH4PlatformMakePopupItem (literal string 0x37D2320 +
//   item ctor 0x1877460 flag 0, the proven Sell Car path; vanilla
//   options pass flag 1 only to resolve a loc string first, both
//   end with the same boxed string at item+0x50),
//   insert via 0x1755B90(coll,index,item) -- byte-for-byte the
//   insert+notify sequence the Units ctor inlines, and the helper
//   the OnOff collection ctor 0x1877610 calls -- then decref the
//   item (insert took its own ref), exactly as vanilla does.
// Getter semantics copied from the UnitsOptions getter 0x1C67BD0:
// *out = collection with net refcount +1, return out; the caller
// releases that ref (dec +8, dtor 0x4B0570 at zero). The cache
// holds the construction ref forever, so the collection and its
// items are never freed under the binding.
extern "C" __declspec(dllexport) void* FH4PlatformMakePopupItem(int id,const wchar_t* text);
struct UnitOptDesc{ unsigned char bytes[0x80]; const char* name;
 const wchar_t* labels[4]; int count; void* coll; volatile LONG calls; };
static UnitOptDesc g_unit_opt_descs[3]={
 {{},"SpeedUnitOptions",{L"Default",L"km/h",L"mph",nullptr},3,nullptr,0},
 {{},"PowerUnitOptions",{L"Default",L"hp",L"kW",L"PS"},4,nullptr,0},
 {{},"TorqueUnitOptions",{L"Default",L"Nm",L"lb-ft",nullptr},3,nullptr,0}};
static volatile LONG g_unit_opt_lock=0;
static void* build_unit_options(int n){
 UnitOptDesc& od=g_unit_opt_descs[n];
 if(od.coll)return od.coll;
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void* (*AllocFn)(size_t,void*); typedef void* (*Fn0)();
 typedef void* (*CtorFn)(void*); typedef void (*InsertFn)(void*,int,void*);
 void* coll=((AllocFn)(base+0x3B2B1F0))(0x50,((Fn0)(base+0x3B5EF40))());
 if(!coll){ plat_log("unit options %s build FAILED alloc null\n",od.name); return nullptr; }
 memset(coll,0,0x50);
 ((CtorFn)(base+0x16A3B90))(coll);
 static const unsigned kUnitsCollVt[5]={0x508D680,0x508D700,0x508D760,0x508D778,0x508D798};
 static const unsigned kUnitsCollVtOff[5]={0x00,0x28,0x30,0x38,0x40};
 for(int i=0;i<5;i++)*(void**)((char*)coll+kUnitsCollVtOff[i])=base+kUnitsCollVt[i];
 plat_log("unit options %s building coll=%p vt=%p refcount=%d inner=%p items=%d\n",
   od.name,coll,*(void**)coll,*(int*)((char*)coll+8),*(void**)((char*)coll+0x48),od.count);
 for(int i=0;i<od.count;i++){
  void* item=FH4PlatformMakePopupItem(i,od.labels[i]);
  if(!item){ plat_log("unit options %s item %d build FAILED, collection incomplete\n",od.name,i); continue; }
  ((InsertFn)(base+0x1755B90))(coll,i,item);
  plat_log("unit options %s item %d item=%p vt=%p index=%d string=%p string_vt=%p refcount=%d\n",
    od.name,i,item,*(void**)item,*(int*)((char*)item+0x48),
    *(void**)((char*)item+0x50),
    *(void**)((char*)item+0x50)?**(void***)((char*)item+0x50):nullptr,
    *(int*)((char*)item+8));
  if(--*(int*)((char*)item+8)==0)((void(*)(void*))(base+0x4B0570))(item);
 }
 void* inner=*(void**)((char*)coll+0x48);
 int inner_count=inner?*(int*)((char*)inner+0x28):-1;
 plat_log("unit options %s built coll=%p refcount=%d inner=%p inner_count=%d\n",
   od.name,coll,*(int*)((char*)coll+8),inner,inner_count);
 od.coll=coll;
 return coll; }
template<int N> static void* unit_options_getter(void* out,void*,void* obj){
 while(InterlockedExchange(&g_unit_opt_lock,1))Sleep(0);
 void* coll=build_unit_options(N);
 InterlockedExchange(&g_unit_opt_lock,0);
 long call=InterlockedIncrement(&g_unit_opt_descs[N].calls);
 if(coll)InterlockedIncrement((volatile LONG*)((char*)coll+8));
 *(void**)out=coll;
 if(call==1)plat_log("unit options getter %s obj=%p out=%p coll=%p refcount=%d (first call)\n",
   g_unit_opt_descs[N].name,obj,out,coll,coll?*(int*)((char*)coll+8):-1);
 return out; }
template<int N> static void* unit_getter(void* out,void*,void* obj){
 int v=FH4PlatformIniInt("mods.ini","settings",g_unit_descs[N].key,0);
 if(v<0)v=0; if(v>g_unit_descs[N].maxv)v=g_unit_descs[N].maxv;
 { static volatile LONG logged[3]={}; if(InterlockedExchange(&logged[N],1)==0) plat_log("unit row getter %s obj=%p value=%d (first call)\n",g_unit_descs[N].name,obj,v); }
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void* (*BoxFn)(void*,int*); return ((BoxFn)(base+0x697AD0))(out,&v); }
template<int N> static void unit_setter(void*,void* obj,void* boxed){
 int v=(boxed&&!IsBadReadPtr(boxed,0x24))?*(int*)((char*)boxed+0x20):-1;
 plat_log("unit row setter %s obj=%p boxed=%p value=%d\n",g_unit_descs[N].name,obj,boxed,v);
 if(v<0)return; if(v>g_unit_descs[N].maxv)v=g_unit_descs[N].maxv;
 FH4PlatformIniSetInt("mods.ini","settings",g_unit_descs[N].key,v); apply_unit_table(g_unit_descs[N].name); }
static DWORD WINAPI unit_desc_thread(LPVOID){
 // Wait for HUD descriptor init (Units getter non-null), then clone
 // Units descriptor x3, rename, prepend to HUD owner property list
 // (owner 0x7F0BA90, head at +0x40). No game calls while waiting.
 ULONGLONG t0=GetTickCount64();
 for(;;){
  unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
  void* units_getter=*(void**)(base+0x7F0DF70+0x40);
  void* units_options_getter=*(void**)(base+0x7F0EC70+0x40);
  void* owner=base+0x7F0BA90;
  void* head=*(void**)((char*)owner+0x40);
  if(units_getter&&units_options_getter&&head==(void*)(base+0x7F0F170)){
   void* getters[3]={(void*)unit_getter<0>,(void*)unit_getter<1>,(void*)unit_getter<2>};
   void* setters[3]={(void*)unit_setter<0>,(void*)unit_setter<1>,(void*)unit_setter<2>};
   for(int i=0;i<3;i++){
    memcpy(g_unit_descs[i].bytes,base+0x7F0DF70,0x80);
    unsigned char* d=g_unit_descs[i].bytes;
    *(void**)(d+0x00)=d+0x20;
    *(void**)(d+0x08)=head;
    *(unsigned*)(d+0x10)=0x80004101+i*2;
    *(void**)(d+0x40)=getters[i];
    *(void**)(d+0x48)=setters[i];
    *(const char**)(d+0x58)=g_unit_descs[i].name;
    *(unsigned*)(d+0x78)=0x80004100+i*2;
    head=d;
   }
   // Option-list descriptors cloned from UnitsOptions (collection
   // type at +0x60 rides along in the clone), read-only like
   // vanilla (setter null), ids continue the unit block.
   void* opt_getters[3]={(void*)unit_options_getter<0>,(void*)unit_options_getter<1>,(void*)unit_options_getter<2>};
   for(int i=0;i<3;i++){
    memcpy(g_unit_opt_descs[i].bytes,base+0x7F0EC70,0x80);
    unsigned char* d=g_unit_opt_descs[i].bytes;
    *(void**)(d+0x00)=d+0x20;
    *(void**)(d+0x08)=head;
    *(unsigned*)(d+0x10)=0x80004107+i*2;
    *(void**)(d+0x40)=opt_getters[i];
    *(void**)(d+0x48)=nullptr;
    *(const char**)(d+0x58)=g_unit_opt_descs[i].name;
    *(unsigned*)(d+0x78)=0x80004106+i*2;
    head=d;
    plat_log("unit options descriptor %s desc=%p type=%p (UnitsOptions type=%p) id=0x%08X getter=%p\n",
      g_unit_opt_descs[i].name,d,*(void**)(d+0x60),
      *(void**)(base+0x7F0EC70+0x60),0x80004106+i*2,opt_getters[i]);
   }
   *(void**)((char*)owner+0x40)=head;
   plat_log("unit descriptors registered after %llums: SpeedUnit/PowerUnit/TorqueUnit prepended to HUD owner list (ids 0x80004100/02/04), SpeedUnitOptions/PowerUnitOptions/TorqueUnitOptions cloned from UnitsOptions (ids 0x80004106/08/0A)\n",
     (unsigned long long)(GetTickCount64()-t0));
   return 0;
  }
  if(GetTickCount64()-t0>120000){ plat_log("unit descriptors TIMEOUT 120s, HUD unit rows will not bind\n"); return 0; }
  Sleep(5);
 }
}
static int g_assume_online=0;
extern "C" __declspec(dllexport) int FH4PlatformIsOnline(){ return g_assume_online; }
extern "C" __declspec(dllexport) void FH4PlatformLog(const char* mod, const char* msg) {
    plat_log("[%s] %s\n", mod, msg);
}
extern "C" __declspec(dllexport) int FH4PlatformSettingInt(const char* mod, const char* key, int def) {
    std::wstring ini = g_mods_dir + L"\\settings.ini";
    std::wstring wmod(mod, mod + strlen(mod)), wkey(key, key + strlen(key));
    return GetPrivateProfileIntW(wmod.c_str(), wkey.c_str(), def, ini.c_str());
}
extern "C" __declspec(dllexport) void FH4PlatformSettingSetInt(const char* mod, const char* key, int v) {
    std::wstring ini = g_mods_dir + L"\\settings.ini";
    std::wstring wmod(mod, mod + strlen(mod)), wkey(key, key + strlen(key));
    wchar_t buf[32]; _snwprintf(buf, 32, L"%d", v);
    WritePrivateProfileStringW(wmod.c_str(), wkey.c_str(), buf, ini.c_str());
}
struct Hotkey { int vk; void (*cb)(); std::string mod; bool down; int modifiers=0; };
static std::vector<Hotkey> g_hotkeys;
extern "C" __declspec(dllexport) void FH4PlatformHotkey(const char* mod, int vk, void (*cb)()) {
    g_hotkeys.push_back({vk, cb, mod, false, 0});
    plat_log("hotkey registered: %s vk=0x%02X\n", mod, vk);
}
extern "C" __declspec(dllexport) void FH4PlatformHotkeyEx(const char* mod,int vk,int modifiers,void(*cb)()){
    g_hotkeys.push_back({vk,cb,mod,false,modifiers});
    plat_log("hotkey registered: %s vk=0x%02X modifiers=%d\n",mod,vk,modifiers);
}
extern "C" __declspec(dllexport) unsigned FH4PlatformPadButtons();
static DWORD WINAPI hotkey_thread(LPVOID) {
    for (;;) {
        Sleep(30);
        HWND fg = GetForegroundWindow();
        DWORD pid = 0;
        if (fg) GetWindowThreadProcessId(fg, &pid);
        if (pid != GetCurrentProcessId()) continue;
        static bool f9down=false; bool f9=(GetAsyncKeyState(VK_F9)&0x8000)!=0; if(f9&&!f9down) hot_reload(); f9down=f9;
        for (auto& h : g_hotkeys) {
            int mods=((GetAsyncKeyState(VK_CONTROL)&0x8000)?1:0)|
                     ((GetAsyncKeyState(VK_SHIFT)&0x8000)?2:0)|
                     ((GetAsyncKeyState(VK_MENU)&0x8000)?4:0);
            bool down = (GetAsyncKeyState(h.vk) & 0x8000) != 0 && mods==h.modifiers;
            if (down && !h.down && h.cb) h.cb();
            h.down = down;
        }
        { unsigned pad=FH4PlatformPadButtons();
          for(auto&c:g_pad_chords){
            bool down=(pad&c.chord)==c.chord;
            if(down&&!c.down&&c.cb)c.cb(c.user);
            c.down=down; } }
    }
}
// Crash report: log exception + module, then let default handling run.
static LONG WINAPI crash_filter(EXCEPTION_POINTERS* ep) {
    unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
    CONTEXT* ctx=ep->ContextRecord;
    plat_log("CRASH: code=0x%08lX addr=%p rva=0x%llX tid=%lu rcx=%p rdx=%p r8=%p r9=%p rax=%p rbx=%p rsi=%p rdi=%p rsp=%p\n",
             ep->ExceptionRecord->ExceptionCode,
             ep->ExceptionRecord->ExceptionAddress,
             (unsigned long long)((unsigned char*)ep->ExceptionRecord->ExceptionAddress-base),
             GetCurrentThreadId(),
             (void*)ctx->Rcx,(void*)ctx->Rdx,(void*)ctx->R8,(void*)ctx->R9,
             (void*)ctx->Rax,(void*)ctx->Rbx,(void*)ctx->Rsi,(void*)ctx->Rdi,(void*)ctx->Rsp);
    // Return addresses on the stack that point into the game image:
    // the log then names the exact caller chain, no guessing.
    unsigned long long* sp=(unsigned long long*)ctx->Rsp;
    int shown=0;
    for(int i=0;i<512&&shown<24;i++){
        if(IsBadReadPtr(sp+i,8))break;
        unsigned long long v=sp[i];
        if(v>=(unsigned long long)base&&v<(unsigned long long)base+0x9B10E00ULL){
            plat_log("CRASH stack[%d] ret rva=0x%llX\n",i,v-(unsigned long long)base);
            shown++;
        }
    }
    // Crash report file (5.1.3): same facts, durable, shareable.
    { SYSTEMTIME st; GetLocalTime(&st); wchar_t ts[64];
      _snwprintf(ts,64,L"%04d%02d%02d-%02d%02d%02d",st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond);
      std::wstring rp=g_mods_dir+L"\\crash-"+ts+L".txt";
      FILE* rf=_wfopen(rp.c_str(),L"w");
      if(rf){ fprintf(rf,"FH4 Mod Platform crash report\ncode=0x%08lX rva=0x%llX tid=%lu\n",
          ep->ExceptionRecord->ExceptionCode,
          (unsigned long long)((unsigned char*)ep->ExceptionRecord->ExceptionAddress-base),
          GetCurrentThreadId());
        fprintf(rf,"stage=[%s] %s\n",g_stage_mod,g_stage);
        fprintf(rf,"rcx=%p rdx=%p r8=%p r9=%p rax=%p rbx=%p rsi=%p rdi=%p rsp=%p\n",
          (void*)ctx->Rcx,(void*)ctx->Rdx,(void*)ctx->R8,(void*)ctx->R9,
          (void*)ctx->Rax,(void*)ctx->Rbx,(void*)ctx->Rsi,(void*)ctx->Rdi,(void*)ctx->Rsp);
        { MEMORY_BASIC_INFORMATION mbi;
          if(VirtualQuery(ep->ExceptionRecord->ExceptionAddress,&mbi,sizeof(mbi))){
            wchar_t mp[MAX_PATH]={0};
            GetModuleFileNameW((HMODULE)mbi.AllocationBase,mp,MAX_PATH);
            fprintf(rf,"fault module: %ls offset=0x%llX\n",mp,
              (unsigned long long)((unsigned char*)ep->ExceptionRecord->ExceptionAddress-(unsigned char*)mbi.AllocationBase));
            plat_log("CRASH fault module: %ls\n",mp); } }
        for(auto&m:g_mods_registered)fprintf(rf,"mod %s %s\n",m.name.c_str(),m.version.c_str());
        for(auto&h:g_hook_registry)fprintf(rf,"hook %s target=0x%llX fn=%p\n",h.kind.c_str(),h.target,h.fn);
        fclose(rf); plat_log("crash report written: %ls\n",rp.c_str()); } }
    return EXCEPTION_CONTINUE_SEARCH;
}
// Command pipe (5.1.3): \\.\pipe\fh4mod-<pid>, one line in
// ("list" or a registered command name), one line reply.
static DWORD WINAPI command_pipe_thread(LPVOID){
 char pname[128]; _snprintf(pname,sizeof pname,"\\\\.\\pipe\\fh4mod-%lu",GetCurrentProcessId());
 plat_log("command pipe listening: %s\n",pname);
 for(;;){
  HANDLE pipe=CreateNamedPipeA(pname,PIPE_ACCESS_DUPLEX,
    PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_WAIT,1,4096,4096,0,nullptr);
  if(pipe==INVALID_HANDLE_VALUE){ plat_log("command pipe create FAILED err=%lu\n",GetLastError()); return 0; }
  if(ConnectNamedPipe(pipe,nullptr)||GetLastError()==ERROR_PIPE_CONNECTED){
    char buf[512]={0}; DWORD r=0;
    if(ReadFile(pipe,buf,sizeof(buf)-1,&r,nullptr)&&r){
      buf[r]=0; while(r&&(buf[r-1]=='\n'||buf[r-1]=='\r'||buf[r-1]==' '))buf[--r]=0;
      char rbuf[4096]={0};
      FH4PlatformRunCommandEx(buf,rbuf,sizeof rbuf);
      std::string reply=rbuf;
      DWORD w=0; WriteFile(pipe,reply.c_str(),(DWORD)reply.size(),&w,nullptr);
      plat_log("command pipe: '%s' -> %s\n",buf,reply.c_str());
    }
  }
  FlushFileBuffers(pipe); DisconnectNamedPipe(pipe); CloseHandle(pipe);
 }
}
static DWORD WINAPI probe_thread(LPVOID) {
    // DualSense platform support: started from the loader path (never
    // DllMain), before the foreground wait, so HID/shim setup is early.
    // No DualSense present = 2 s rescan only. See dualsense_platform.cpp.
    fh4_ds_start(g_mods_dir.c_str(), g_dir.c_str());
    // Wait until the game window has been foreground for 3s straight
    // (past the legal screen), max 90s. Intermittent freeze = race.
    {
        int stable = 0;
        for (int i = 0; i < 180 && stable < 12; i++) {
            Sleep(500);
            HWND fg = GetForegroundWindow();
            DWORD pid = 0;
            if (fg) GetWindowThreadProcessId(fg, &pid);
            if (pid == GetCurrentProcessId()) stable++; else stable = 0;
        }
        Sleep(5000);
        // Also wait for CDatabase object: proof game passed legal screen.
        unsigned char* base = (unsigned char*)GetModuleHandleW(nullptr);
        void** global = (void**)(base + 0x7F7C7C0);
        for (int i = 0; i < 240 && !*global; i++) Sleep(500);
    }
    std::wstring mods = g_dir + L"\\fh4-mods";
    CreateDirectoryW(mods.c_str(), nullptr);
    std::wstring logpath = mods + L"\\platform.log";
    FILE* log = _wfopen(logpath.c_str(), L"a");
    if (!log) return 0;
    fprintf(log, "FH4 Mod Platform 5.2.12 loaded as dinput8.dll\n");
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    fprintf(log, "process exe: %ls\n", exe);
    fprintf(log, "pid: %lu\n", GetCurrentProcessId());
    log_pe(log, exe);
    // List mod DLLs waiting in fh4-mods (not loaded yet in the probe).
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((mods + L"\\*.dll").c_str(), &fd);
    int count = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do { fprintf(log, "mod dll present: %ls\n", fd.cFileName); count++; } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    fprintf(log, "fh4-mods dll count: %d\n", count);
    bool known = exe_known(log); set_stage("platform",known?"exe-known":"exe-unknown");
    fclose(log);
    g_mods_dir = mods;
    if (!known) return 0;
    set_stage("platform","before-install-sql"); install_sql_service(); set_stage("platform","after-install-sql");
    // 4.6.0: wheel spacers + ride height moved to fitmentplus.dll (FH4 Fitment+).
    set_stage("platform","load-mods-start");
    // Load mod DLLs honoring mods.ini enable + order; unlisted mods
    // load afterwards alphabetically, enabled by default.
    {
        auto ini = read_mods_ini(mods);
        std::map<std::wstring,int> enabled;
        std::vector<std::wstring> order;
        for (auto& kv : ini) { enabled[kv.first] = kv.second; order.push_back(kv.first); }
        std::vector<std::wstring> present;
        WIN32_FIND_DATAW mfd;
        HANDLE mh = FindFirstFileW((mods + L"\\*.dll").c_str(), &mfd);
        if (mh != INVALID_HANDLE_VALUE) {
            do { present.push_back(mfd.cFileName); } while (FindNextFileW(mh, &mfd));
            FindClose(mh);
        }
        std::sort(present.begin(), present.end());
        std::vector<std::wstring> load_list;
        for (auto& name : order) {
            std::wstring dll = name + L".dll";
            if (std::find(present.begin(), present.end(), dll) != present.end())
                load_list.push_back(dll);
        }
        for (auto& dll : present)
            if (std::find(load_list.begin(), load_list.end(), dll) == load_list.end())
                load_list.push_back(dll);
        for (auto& dll : load_list) {
            std::wstring name = dll.substr(0, dll.size() - 4);
            auto it = enabled.find(name);
            if (it != enabled.end() && it->second == 0) {
                plat_log("mod disabled by mods.ini: %ls\n", dll.c_str());
                continue;
            }
            if (g_assume_online) {
                wchar_t ini2[MAX_PATH];
                _snwprintf(ini2,MAX_PATH,L"%ls\\mods.ini",mods.c_str());
                if (GetPrivateProfileIntW(L"offline",name.c_str(),0,ini2)) {
                    plat_log("mod skipped (offline-only, online assumed): %ls\n",dll.c_str());
                    continue;
                }
            }
            std::wstring mp = mods + L"\\" + dll;
            { char sb[128]; _snprintf(sb,sizeof sb,"load-dll %ls",dll.c_str()); set_stage("platform",sb); }
            HMODULE mod = LoadLibraryW(mp.c_str());
            plat_log("mod load: %ls -> %s (err %lu)\n", dll.c_str(),
                     mod ? "ok" : "FAILED", GetLastError());
            if (mod) { g_loaded.push_back({dll, mod});
                auto init = (void (*)(const char*))GetProcAddress(mod, "FH4ModInit");
                if (init) {
                    char dirbuf[MAX_PATH];
                    WideCharToMultiByte(CP_UTF8, 0, mods.c_str(), -1, dirbuf, MAX_PATH, nullptr, nullptr);
                    { char sb[128]; _snprintf(sb,sizeof sb,"mod-init-start %ls",dll.c_str()); set_stage("platform",sb); }
                    init(dirbuf);
                    { char sb[128]; _snprintf(sb,sizeof sb,"mod-init-end %ls",dll.c_str()); set_stage("platform",sb); }
                    plat_log("mod init called: %ls\n", dll.c_str());
                }
            }
        }
        SetUnhandledExceptionFilter(crash_filter);
        HANDLE ht = CreateThread(nullptr, 0, hotkey_thread, nullptr, 0, nullptr);
        if (ht) CloseHandle(ht);
        FH4PlatformSaveSnapshot();
        if(FH4PlatformIniInt("mods.ini","settings","updates_on_start",1))
          FH4PlatformCheckUpdates();
        else plat_log("update check skipped at startup: mods.ini [settings] updates_on_start=0\n");
        set_stage("platform","platform-ok idle");
        plat_log("platform ok: dinput8 + loader + add_sql + api + mediapc-gen + hotreload(F9) running, %d mods registered\n",
                 (int)g_mods_registered.size());
        { // Session record (5.1.3): sessions/<ts>.txt + last-session.txt
          ensure_dir(mods+L"\\sessions");
          SYSTEMTIME st; GetLocalTime(&st); wchar_t ts[64];
          _snwprintf(ts,64,L"%04d%02d%02d-%02d%02d%02d",st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond);
          std::wstring sp=mods+L"\\sessions\\"+ts+L".txt";
          FILE* sf=_wfopen(sp.c_str(),L"w");
          if(sf){ fprintf(sf,"FH4 Mod Platform session %ls\npid=%lu mods=%d\n",ts,GetCurrentProcessId(),(int)g_mods_registered.size());
            for(auto&m:g_mods_registered)fprintf(sf,"mod %s %s %s\n",m.name.c_str(),m.version.c_str(),m.repo.c_str());
            fclose(sf); CopyFileW(sp.c_str(),(mods+L"\\last-session.txt").c_str(),FALSE);
            plat_log("session record written: %ls id=%s\n",sp.c_str(),g_session_id.c_str()); }
          FILE* jf=_wfopen((mods+L"\\platform-session.json").c_str(),L"w");
          if(jf){ fprintf(jf,"{\"session_id\":\"%s\",\"pid\":%lu,\"mods\":[",g_session_id.c_str(),GetCurrentProcessId());
            for(size_t i=0;i<g_mods_registered.size();i++)
              fprintf(jf,"%s{\"name\":\"%s\",\"version\":\"%s\",\"repo\":\"%s\"}",i?",":"",
                g_mods_registered[i].name.c_str(),g_mods_registered[i].version.c_str(),g_mods_registered[i].repo.c_str());
            fprintf(jf,"],\"state\":\"running\"}\n"); fclose(jf); }
          InterlockedExchange(&g_mods_loaded,1);
          install_telemetry_hook(); // after mods: nitro/airride identity first
          { HANDLE pt=CreateThread(nullptr,0,command_pipe_thread,nullptr,0,nullptr);
            if(pt)CloseHandle(pt); } }
    }
    return 0;
    fprintf(log, "unreachable\n");
    fclose(log);
    return 0;
}

// ---- 4.6.0 SkipIntro (platform.ini, default false); the main-menu
// skip option was removed in 4.7.0 at Levente's request.
// Audit: docs/anchors-skipintro.md. SkipIntro: startup builder callback
// in .data global 0x7F7D570; CAS to trampoline, epsilon durations, drop
// type-2 bk2 entry.
static int g_skip_intro=0;
typedef long long (*BuilderFn)(void*,int,int,int,long long);
static BuilderFn g_orig_builder=nullptr; static volatile LONG g_tramp_fired=0;
static long long startup_trampoline(void* vec,int a,int b,int c,long long d){
  long long r=g_orig_builder(vec,a,b,c,d);
  InterlockedExchange(&g_tramp_fired,1);
  unsigned char* v=(unsigned char*)vec;
  unsigned count=*(unsigned*)(v+0x880);
  plat_log("skipintro trampoline fired builder=%p count=%u\n",(void*)g_orig_builder,count);
  unsigned out=0;
  for(unsigned i=0;i<count && i<8;i++){ unsigned char* e=v+0x80+i*0x110;
    unsigned type=*(unsigned*)(e+0x20); double st=*(double*)(e+0x28), du=*(double*)(e+0x30);
    const char* path=(const char*)(e+0x50);
    if(*(unsigned long long*)(e+0x60)>=0x10) path=*(const char**)(e+0x50);
    plat_log("skipintro entry %u type=%u start=%.2f dur=%.2f path=%.80s\n",i,type,st,du,IsBadReadPtr(path,1)?"?":path);
    if(type==2){ plat_log("skipintro entry %u video dropped\n",i); continue; }
    if(out!=i) memcpy(v+0x80+out*0x110,e,0x110);
    unsigned char* o=v+0x80+out*0x110; *(double*)(o+0x28)=0.0; *(double*)(o+0x30)=0.01; out++;
  }
  *(unsigned*)(v+0x880)=out;
  plat_log("skipintro done count %u -> %u, durations epsilon 0.01\n",count,out);
  return r;
}
static DWORD WINAPI skip_intro_thread(LPVOID){
  unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
  DWORD pe=*(DWORD*)(base+0x3C); DWORD stamp=*(DWORD*)(base+pe+8);
  DWORD sz=*(DWORD*)(base+pe+24+56);
  if(stamp!=0x655E0821||sz!=0x09B10E00){ plat_log("skipintro: unknown build, disabled\n"); return 0; }
  void** global=(void**)(base+0x7F7D570);
  void* normal=base+0x2B6D350; void* alt=base+0x2B6D1C0;
  ULONGLONG t0=GetTickCount64();
  plat_log("skipintro: polling builder registration global 0x7F7D570\n");
  for(;;){ void* cur=*global;
    if(cur==normal||cur==alt){
      g_orig_builder=(BuilderFn)cur;
      void* prev=InterlockedCompareExchangePointer((void* volatile*)global,(void*)startup_trampoline,cur);
      plat_log("skipintro: registration observed builder=%p at %llums CAS %s\n",cur,
        (unsigned long long)(GetTickCount64()-t0),prev==cur?"ok":"FAILED");
      break;
    }
    if(GetTickCount64()-t0>30000){ plat_log("skipintro: registration not observed in 30s (value=%p), vanilla intro\n",cur); return 0; }
    SwitchToThread();
  }
  for(int i=0;i<60 && !g_tramp_fired;i++) Sleep(500);
  if(!g_tramp_fired) plat_log("skipintro: trampoline not fired in 30s, consumer won race or skipped\n");
  return 0;
}
static void start_skip_options(){
  std::wstring ini=g_mods_dir+L"\\platform.ini";
  if(GetFileAttributesW(ini.c_str())==INVALID_FILE_ATTRIBUTES){
    FILE* f=_wfopen(ini.c_str(),L"w");
    if(f){ fprintf(f,"[platform]\nSkipIntro=0\n"); fclose(f); }
  }
  // 4.7.0: main-menu skip removed entirely; strip stale key from existing ini.
  WritePrivateProfileStringW(L"platform",L"SkipMainMenu",nullptr,ini.c_str());
  g_skip_intro=GetPrivateProfileIntW(L"platform",L"SkipIntro",0,ini.c_str());
  g_assume_online=GetPrivateProfileIntW(L"platform",L"AssumeOnline",0,ini.c_str());
  plat_log("online state source: platform.ini AssumeOnline=%d (no proven game flag anchor yet)\n",g_assume_online);
  plat_log("platform.ini SkipIntro=%d (default 0)\n",g_skip_intro);
  if(g_skip_intro){ HANDLE t=CreateThread(nullptr,0,skip_intro_thread,nullptr,0,nullptr); if(t)CloseHandle(t); }
}

extern "C" __declspec(dllexport) BOOL WINAPI FH4ProbeDllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }

// 5.1.5: mods.ini preservation. The zip no longer ships mods.ini (only
// mods.ini.default), so extracting a new version cannot reset toggles.
// Called synchronously from DllMain before any thread spawns, i.e.
// before every reader (mediapc page generation, mod loader, handler).
// Missing file: write the shipped defaults (same relative order as
// the 5.1.4 shipped ini, shipped DLLs only). Existing file: merge
// only -- stamp the modscommand version, add any missing shipped
// [mods] keys with defaults, and (5.1.8) ensure the shipped
// slider/choice [rows] declarations + their [settings] defaults
// (Power Unit choice re-added now that choice rows render;
// Sell Price Percent slider). [rows] declarations are
// platform-owned rendering, so a stale form is overwritten;
// existing [settings] values and toggle order are never changed.
static void ensure_mods_ini(){
  std::wstring ini=g_mods_dir+L"\\mods.ini";
  if(GetFileAttributesW(ini.c_str())==INVALID_FILE_ATTRIBUTES){
    FILE* f=_wfopen(ini.c_str(),L"w");
    if(f){
      fprintf(f,"[mods]\nautoshow=1\nmodscommand=1\nliverymod=1\nprobe=0\n"
                "sellcar=1\nfitmentplus=1\n"
                "[settings]\nautoshow_all=1\nliverymod_log=1\n"
                "probe_verbose=1\nupdates_on_start=1\n"
                "modscommand_powerunits=0\nmodscommand_speedunits=0\n"
                "modscommand_torqueunits=0\nsellcar_pricepercent=100\n"
                "[platform]\nForceSolo=0\n"
                "[sellcar]\nEnabled=1\n"
                "[versions]\nautoshow=1.0.0\nfitmentplus=1.0.0\n"
                "sellcar=1.0.0\nliverymod=1.0.0\nmodscommand=5.2.12\n"
                "[rows]\n"
                "sellcar_pricepercent=Sell Price Percent|1|10|100|5\n");
      fclose(f);
      plat_log("mods.ini missing: wrote shipped defaults (6 mods, toggles at default)\n");
    } else plat_log("mods.ini missing and default write FAILED err=%lu\n",GetLastError());
    return;
  }
  int changes=0;
  wchar_t buf[128];
  // Sentinel distinguishes "key absent" from "key present, empty".
  auto present=[&](const wchar_t* sec,const wchar_t* key)->bool{
    return GetPrivateProfileStringW(sec,key,L"\x01absent",buf,128,ini.c_str())>0
           && wcscmp(buf,L"\x01absent")!=0; };
  // 5.1.8 shipped [rows] declarations (platform-owned rendering):
  // Power Unit choice (re-added, choice rows render now) and Sell
  // Price Percent slider (the shipped real slider row). Overwrite
  // a stale declaration form; add missing [settings] defaults
  // only, never overwrite a user value.
  // 5.1.9: Power Unit moved to HUD & Gameplay under Units; delete
  // its Mods-page [rows] declaration, keep the [settings] value.
  if(present(L"rows",L"modscommand_powerunits")){
    WritePrivateProfileStringW(L"rows",L"modscommand_powerunits",nullptr,ini.c_str());
    plat_log("mods.ini merge: removed [rows] modscommand_powerunits (Power Unit now in HUD & Gameplay under Units)\n");
    changes++; }
  // 5.1.9 Default option shifts unit values (power 0 hp -> 1 hp);
  // migrate once, guarded by units_v2 flag.
  if(!present(L"settings",L"modscommand_units_v2")){
    if(present(L"settings",L"modscommand_powerunits")){
      int old=_wtoi(buf);
      wchar_t nv[16]; _snwprintf(nv,16,L"%d",old+1);
      WritePrivateProfileStringW(L"settings",L"modscommand_powerunits",nv,ini.c_str());
      plat_log("mods.ini merge: migrated powerunits %d -> %d (Default option added)\n",old,old+1); changes++; }
    WritePrivateProfileStringW(L"settings",L"modscommand_units_v2",L"1",ini.c_str()); changes++; }
  for(auto k:{L"modscommand_powerunits",L"modscommand_speedunits",L"modscommand_torqueunits"})
    if(!present(L"settings",k)){
      WritePrivateProfileStringW(L"settings",k,L"0",ini.c_str());
      plat_log("mods.ini merge: added missing [settings] %ls=0\n",k); changes++; }
  const struct{const wchar_t* key; const wchar_t* decl; const wchar_t* def;} shipped_rows[]={
    {L"sellcar_pricepercent",L"Sell Price Percent|1|10|100|5",L"100"}};
  for(auto& r:shipped_rows){
    if(!present(L"rows",r.key)||wcscmp(buf,r.decl)!=0){
      WritePrivateProfileStringW(L"rows",r.key,r.decl,ini.c_str());
      plat_log("mods.ini merge: ensured [rows] %ls=%ls\n",r.key,r.decl); changes++; }
    if(!present(L"settings",r.key)){
      WritePrivateProfileStringW(L"settings",r.key,r.def,ini.c_str());
      plat_log("mods.ini merge: added missing [settings] %ls=%ls\n",r.key,r.def); changes++; } }
  if(!present(L"versions",L"modscommand")||wcscmp(buf,L"5.2.12")!=0){
    WritePrivateProfileStringW(L"versions",L"modscommand",L"5.2.12",ini.c_str());
    plat_log("mods.ini merge: stamped [versions] modscommand=5.2.12\n"); changes++; }
  const struct{const wchar_t* name; const wchar_t* def;} shipped[]={
    {L"autoshow",L"1"},{L"modscommand",L"1"},{L"liverymod",L"1"},
    {L"probe",L"0"},{L"sellcar",L"1"},{L"fitmentplus",L"1"}};
  for(auto& m:shipped) if(!present(L"mods",m.name)){
    WritePrivateProfileStringW(L"mods",m.name,m.def,ini.c_str());
    plat_log("mods.ini merge: added missing [mods] %ls=%ls (existing toggles untouched)\n",
             m.name,m.def); changes++; }
  plat_log("mods.ini merge done: %d change(s), existing toggles/order preserved\n",changes);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(inst, path, MAX_PATH);
        g_dir = path;
        size_t slash = g_dir.find_last_of(L'\\');
        if (slash != std::wstring::npos) g_dir.resize(slash);
        g_mods_dir = g_dir + L"\\fh4-mods"; CreateDirectoryW(g_mods_dir.c_str(), nullptr);
        // 5.1.5: initialize both log locks here, before plat_log and
        // before any thread spawns (plat_log lazy-init race fix).
        InitializeCriticalSection(&g_log_lock);
        InterlockedExchange(&g_log_lock_ready,1);
        InitializeCriticalSection(&g_mclg_lock);
        InterlockedExchange(&g_mclg_lock_ready,1);
        { FILE* f=_wfopen((g_mods_dir+L"\\platform.log").c_str(),L"w"); if(f)fclose(f); }
        g_stage_tick=GetTickCount64();
        { SYSTEMTIME st; GetLocalTime(&st); char sid[64];
          _snprintf(sid,sizeof sid,"%04d%02d%02d-%02d%02d%02d-%lu",st.wYear,st.wMonth,st.wDay,
            st.wHour,st.wMinute,st.wSecond,GetCurrentProcessId());
          g_session_id=sid; }
        ensure_mods_ini(); // 5.1.5: before thread spawns / any mods.ini reader
        InterlockedExchange(&g_modscommand_enabled,
          GetPrivateProfileIntW(L"mods",L"modscommand",1,
            (g_mods_dir+L"\\mods.ini").c_str())?1:0);
        plat_log("modscommand enabled captured at startup: %ld (handler gates on this, not live ini)\n",
                 (long)g_modscommand_enabled);
        plat_log("FH4 Mod Platform 5.2.12 session start, heartbeat every 2s, stall watchdog 10s\n");
        SetUnhandledExceptionFilter(crash_filter); // 4.8.8: from attach, so startup crash logs RVA
        set_stage("platform","dllmain-attach"); start_skip_options();
        HANDLE eb = CreateThread(nullptr, 0, early_bind_thread, nullptr, 0, nullptr); if (eb) CloseHandle(eb); // 5.0.0: command bindings before pause page caches vanilla commands
        HANDLE hb = CreateThread(nullptr, 0, heartbeat_thread, nullptr, 0, nullptr); if (hb) CloseHandle(hb);
        HANDLE mt = CreateThread(nullptr, 0, mediapc_thread, nullptr, 0, nullptr); if (mt) CloseHandle(mt);
        HANDLE ut = CreateThread(nullptr, 0, unit_desc_thread, nullptr, 0, nullptr); if (ut) CloseHandle(ut); // 5.1.9 HUD unit rows
        HANDLE uw = CreateThread(nullptr, 0, unit_table_thread, nullptr, 0, nullptr); if (uw) CloseHandle(uw); // 5.1.9 unit table patch
        HANDLE ot = CreateThread(nullptr, 0, own_register_thread, nullptr, 0, nullptr); if (ot) CloseHandle(ot); // 4.8.5 early behavior registration, beat stateflow parse
        HANDLE mh = CreateThread(nullptr, 0, mgr_hook_thread, nullptr, 0, nullptr); if (mh) CloseHandle(mh); // 4.8.9 scene-manager slot5 hook for scene 1000
        HANDLE t = CreateThread(nullptr, 0, probe_thread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);

    }
    return TRUE;
}
// ---- Hook API: vtable/descriptor/data entry points (no code patching) ----
extern "C" __declspec(dllexport) void* FH4PlatformGameBase(){ return GetModuleHandleW(nullptr); }
extern "C" __declspec(dllexport) void* FH4PlatformHookVtable(void* obj,int slot,void* fn){
 if(!obj||slot<0||slot>=256||!fn){plat_log("hook vtable rejected obj=%p slot=%d\n",obj,slot);return nullptr;}
 void** vt=*(void***)obj; void* orig=vt[slot];
 void** copy=(void**)VirtualAlloc(nullptr,256*sizeof(void*),MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
 if(!copy)return nullptr; memcpy(copy,vt,256*sizeof(void*)); copy[slot]=fn;
 InterlockedExchangePointer((void* volatile*)obj,copy);
 set_stage("platform","hook-vtable"); plat_log("hook vtable obj=%p slot=%d orig=%p fn=%p\n",obj,slot,orig,fn); return orig;
}
extern "C" __declspec(dllexport) void* FH4PlatformHookDescriptor(unsigned rva,int is_setter,void* fn){
 register_hook(is_setter?"descriptor-setter":"descriptor-getter",rva,fn);
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr); void** p=(void**)(base+rva+(is_setter?0x48:0x40));
 void* orig=*p; *p=fn; set_stage("platform","hook-descriptor"); plat_log("hook descriptor rva=0x%X setter=%d orig=%p fn=%p\n",rva,is_setter,orig,fn); return orig;
}
extern "C" __declspec(dllexport) void* FH4PlatformCall(unsigned rva){ return (unsigned char*)GetModuleHandleW(nullptr)+rva; }
// ---- 4.0.0 batch: mediapc generation, hot reload, updates, snapshots, upgrades ----
#include "mediapc_embedded.h"
static void ensure_dir(const std::wstring& p){ CreateDirectoryW(p.c_str(),nullptr); }
static void write_if_missing(const std::wstring& path,const unsigned char* data,size_t n){
 // platform-owned mediapc files: write when missing OR content differs,
 // so a platform update actually replaces the old XAML/stateflow.
 FILE*cur=_wfopen(path.c_str(),L"rb");
 if(cur){ fseek(cur,0,SEEK_END); long sz=ftell(cur); fseek(cur,0,SEEK_SET);
   if(sz==(long)n){ unsigned char* buf=(unsigned char*)malloc(n?n:1);
     if(buf && fread(buf,1,n,cur)==n && !memcmp(buf,data,n)){ free(buf); fclose(cur); return; }
     if(buf) free(buf); }
   fclose(cur); }
 FILE*f=_wfopen(path.c_str(),L"wb"); if(!f)return; fwrite(data,1,n,f); fclose(f);
}
// 4.2.8: log every mediapc file (relative path, size, FNV-1a 64 hash) so the
// log proves exactly which overrides the game can see at startup.
static int g_mediapc_logged=0;
static void log_mediapc_walk(const std::wstring& dir,const std::wstring& rel,int depth){
 if(depth>6||g_mediapc_logged>=300) return;
 WIN32_FIND_DATAW fd; HANDLE h=FindFirstFileW((dir+L"\\*").c_str(),&fd);
 if(h==INVALID_HANDLE_VALUE) return;
 do{ if(!wcscmp(fd.cFileName,L".")||!wcscmp(fd.cFileName,L"..")) continue;
  std::wstring p=dir+L"\\"+fd.cFileName, r=rel.empty()?std::wstring(fd.cFileName):rel+L"\\"+fd.cFileName;
  if(fd.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY){ log_mediapc_walk(p,r,depth+1); continue; }
  unsigned long long hash=1469598103934665603ULL; long long sz=0;
  FILE*f=_wfopen(p.c_str(),L"rb");
  if(f){ unsigned char buf[8192]; size_t n; while((n=fread(buf,1,sizeof(buf),f))>0){ sz+=(long long)n;
    for(size_t i=0;i<n;i++){ hash^=buf[i]; hash*=1099511628211ULL; } } fclose(f); }
  plat_log("mediapc file: %ls size=%lld fnv1a64=%016llX\n",r.c_str(),sz,hash);
  g_mediapc_logged++;
 }while(FindNextFileW(h,&fd));
 FindClose(h);
}
// ---- 4.8.5: OWN Mods page XAML from mods.ini (FH3 structure) ----
// Installed list = [mods] entries; per-mod settings = [settings] keys with
// "<mod>_" prefix plus keys in a [<mod>] section (except Enabled, which is
// the top row). Both views live on the repurposed HUD page; visibility is
// bound to hijacked descriptor getters in modscommand (view state), so no
// borrowed options XAML and no stateflow override is needed. Descriptor
// pools below MUST stay in sync with modscommand.cpp.
static const char* kRowProps[]={"CameraAngle","Map","Anna","QuickChat","Timers","WrongWay",
 "NamesOverCars","Speedometer","Units","Ghosts","RaceFeats","EnableDrivatarLiveries"};
// 4.8.5: ONLY descriptors unreferenced elsewhere in the HUD template.
// 4.7.0 hijacked TelemetryDataOutAddressOptions/HUDSafeFrameMargin/
// NormalizedHUDSafeFrame*/DriftHeadMotionStrength/LookSpeed, which the
// collapsed template rows still bind with their original types
// (collection/Thickness/float/slider), crashing page creation.
static const char* kVisProps[]={"CameraAngleOptions","SpeedometerOptions","UnitsOptions",
 "PartyPrivacyOptions","CrossPlayOptions","OnlineFreeroamRewindModeOptions","DriftHeadMotionOptions",
 "HorizonPromoCarLabelOptions","EnablePlayerLiveries","MinorNotifications",
 "ActivityInviteNotifications","CrossPlay","ShowLeaderboardTimesForAllPlatforms","PartyPrivacy"};
// 5.1.8: slider range/step and choice list ride along from the
// [rows] declaration: label|1|min|max|step, label|2|a;b;c.
struct PageSetting{std::string section,key,label;int type=0;
 int min_v=0,max_v=100,step=1; std::string choices;};
struct PageMod{std::string key,display,version,desc; std::vector<PageSetting> settings;};
static std::string xml_esc(const std::string& s){std::string o;for(char c:s){if(c=='&')o+="&amp;";else if(c=='<')o+="&lt;";else if(c=='>')o+="&gt;";else if(c=='"')o+="&quot;";else o+=c;}return o;}
static std::string prettify(const std::string& s){std::string o=s;bool up=true;for(size_t i=0;i<o.size();i++){if(o[i]=='_'||o[i]=='-'){o[i]=' ';up=true;}else if(up){o[i]=toupper((unsigned char)o[i]);up=false;}}return o;}
static std::string mod_display(const std::string& k){
 if(k=="autoshow")return "Autoshow"; if(k=="fitmentplus")return "FH4 Fitment+";
 if(k=="sellcar")return "Sell Car"; if(k=="liverymod")return "LiveryMod";
 if(k=="modscommand")return "Mods Page"; if(k=="uiprobe")return "Uiprobe";
 if(k=="wirehook")return "Wirehook"; if(k=="memdump")return "Memdump";
 return prettify(k);}
static std::string mod_desc(const std::string& k){
 if(k=="autoshow")return "Every car available in the autoshow.";
 if(k=="fitmentplus")return "Wheel spacers and extended ride height.";
 if(k=="sellcar")return "Sell cars from the garage for credits.";
 if(k=="liverymod")return "PNG pictures as livery decals.";
 if(k=="modscommand")return "The Mods page itself.";
 if(k=="hello")return "Platform test mod.";
 if(k=="uiprobe")return "UI anchor probe.";
 if(k=="probe")return "Read-only anchor probe.";
 if(k=="wirehook")return "Inline-hook test. Crashes the game, keep off.";
 if(k=="memdump")return "Memory image dump. Keep off.";
 return "FH4 mod.";}
static std::vector<PageMod> read_page_mods(const std::wstring& ini){
 std::vector<PageMod> mods; std::map<std::string,std::vector<std::pair<std::string,std::string>>> sections;
 FILE*f=_wfopen(ini.c_str(),L"r"); if(!f)return mods;
 char line[512]; std::string sec;
 while(fgets(line,sizeof(line),f)){ std::string t=line;
  t.erase(std::remove_if(t.begin(),t.end(),[](char c){return c=='\r'||c=='\n'||c=='\t';}),t.end());
  size_t b=t.find_first_not_of(' '); if(b==std::string::npos)continue; t=t.substr(b);
  if(t[0]==';'||t[0]=='#')continue;
  if(t[0]=='['){size_t e=t.find(']');sec=(e==std::string::npos)?"":t.substr(1,e-1);continue;}
  size_t eq=t.find('='); if(eq==std::string::npos)continue;
  std::string key=t.substr(0,eq); key.erase(std::remove(key.begin(),key.end(),' '),key.end());
  std::string val=t.substr(eq+1);
  sections[sec].push_back({key,val}); }
 fclose(f);
 std::map<std::string,std::string> versions;
 for(auto&kv:sections["versions"])versions[kv.first]=kv.second;
 for(auto&kv:sections["mods"]){
  if((int)mods.size()>=12){plat_log("mods page: mod %s over 12-mod cap, not shown\n",kv.first.c_str());continue;}
  PageMod m; m.key=kv.first; m.display=mod_display(kv.first);
  m.version=versions.count(kv.first)?versions[kv.first]:"1.0.0"; m.desc=mod_desc(kv.first);
  std::string prefix=kv.first+"_";
  for(auto&sk:sections["settings"]) if(sk.first.rfind(prefix,0)==0) m.settings.push_back({"settings",sk.first,"",0});
  for(auto&sk:sections[kv.first]) if(sk.first!="Enabled") m.settings.push_back({kv.first,sk.first,"",0});
  // [rows] declarations (5.1.3, extended 5.1.8, backward compat):
  //   <mod>_<key>=Label|0            on/off
  //   <mod>_<key>=Label|1|min|max|step   slider (step optional)
  //   <mod>_<key>=Label|2|hp;kW;PS       choice
  //   <mod>_<key>=Label|3            link (enter-only)
  for(auto&rk:sections["rows"]) if(rk.first.rfind(prefix,0)==0){
    std::vector<std::string> parts; size_t at=0;
    while(true){ size_t e=rk.second.find('|',at);
      parts.push_back(rk.second.substr(at,e==std::string::npos?e:e-at));
      if(e==std::string::npos)break; at=e+1; }
    std::string lab=parts.empty()?"":parts[0];
    int type=parts.size()>1?atoi(parts[1].c_str()):0;
    PageSetting decl{"settings",rk.first,lab,type};
    if(type==1){ decl.min_v=parts.size()>2?atoi(parts[2].c_str()):0;
      decl.max_v=parts.size()>3?atoi(parts[3].c_str()):100;
      decl.step=parts.size()>4?atoi(parts[4].c_str()):1;
      if(decl.step<=0)decl.step=1;
      if(decl.max_v<decl.min_v)decl.max_v=decl.min_v; }
    if(type==2&&parts.size()>2) decl.choices=parts[2];
    bool found=false;
    for(auto&st:m.settings) if(st.section=="settings"&&st.key==rk.first){
      st.label=decl.label; st.type=decl.type; st.min_v=decl.min_v;
      st.max_v=decl.max_v; st.step=decl.step; st.choices=decl.choices;
      found=true; }
    if(!found) m.settings.push_back(decl); }
  if((int)m.settings.size()>11)m.settings.resize(11);
  mods.push_back(m); }
 return mods;}
static std::string setting_label(const PageMod& m,const PageSetting& s){
 if(!s.label.empty())return s.label;
 std::string k=s.key; std::string prefix=m.key+"_";
 if(k.rfind(prefix,0)==0)k=k.substr(prefix.size());
 return prettify(k);}
static void generate_mods_page(const std::wstring& mediapc){
 std::wstring ini=g_dir+L"\\fh4-mods\\mods.ini";
 std::vector<PageMod> mods=read_page_mods(ini);
 plat_log("mods page generate: %d mods from mods.ini\n",(int)mods.size());
 // manifest for modscommand (same order/settings the XAML was built from)
 { FILE*f=_wfopen((g_dir+L"\\fh4-mods\\mods-page.txt").c_str(),L"w");
   if(f){ for(size_t i=0;i<mods.size();i++){ fprintf(f,"mod|%s|%s|%s\n",mods[i].key.c_str(),mods[i].display.c_str(),mods[i].version.c_str());
     for(auto&s:mods[i].settings)fprintf(f,"setting|%d|%s|%s|%d|%s|%d|%d|%d|%s\n",(int)i,s.section.c_str(),s.key.c_str(),s.type,setting_label(mods[i],s).c_str(),s.min_v,s.max_v,s.step,s.choices.c_str()); }
     fclose(f); } }
 std::string titles,items,rows;
 // 5.0.2 audit: Visibility="{Binding <Object/int desc>, Converter=
 // A_FZBooleanToVisibilityConverter}" is rejected at bind time (vanilla
 // only binds bool-typed descriptors there; vis getter never called,
 // every row visible). DataTrigger on the same descriptor subscribes
 // fine (vanilla precedent) and vis raises re-evaluate it.
 auto vis_style=[&](const char* target,int group,const std::string& extra=""){
  // 5.0.3: vanilla forms only. ContentControl/Slider are
  // default-namespace (never local:), SpinnerControl TargetType
  // is {x:Type ...}, and DataTrigger value is explicit
  // System:Int32 (first 8 vis descriptors are Object-typed,
  // string "1" comparison unreliable). 5.1.8: Slider branch
  // (vanilla A_HUDOptions DriftHead sliders) + extra setters.
  std::string t=target;
  bool spinner=t=="SpinnerControl", slider=t=="Slider";
  std::string elem=spinner?"local:SpinnerControl":t;
  return "<"+elem+".Style><Style TargetType=\""+
    (spinner?"{x:Type local:SpinnerControl}":t)+
    "\" BasedOn=\"{StaticResource "+(spinner
      ?"A_Style_SpinnerControl_Default_InItemsList"
      :slider?"A_Style_Slider_Options_InItemsList"
      :"A_Style_ContentControl_ScreenTitleBlock")+
    "}\"><Setter Property=\"Visibility\" Value=\"Collapsed\"/>"+extra+
    "<Style.Triggers>"
    "<DataTrigger Binding=\"{Binding "+kVisProps[group]+"}\">"
    "<DataTrigger.Value><System:Int32>1</System:Int32></DataTrigger.Value>"
    "<Setter Property=\"Visibility\" Value=\"Visible\"/></DataTrigger>"
    "</Style.Triggers></Style></"+elem+".Style>"; };
 auto title=[&](const std::string& text,int group){
   std::string tkey="A_DataItem_ModsTitle"+std::to_string(group);
   items+="            <local:TileMenuDataItem x:Key=\""+tkey+"\" Heading=\""+xml_esc(text)+"\" Description=\""+xml_esc(text)+"\" />\n";
   // 5.0.2 audit: literal Heading path is dead (no vanilla non-empty
   // literal Heading; DriftHead Heading is Loc). Literal Content has
   // shipped precedent (A_DebugThumbnailEditor, same title style).
   titles+="                        <ContentControl Tag=\"{local:Loc ScreenTitles.IDS_MyProfile}\" Content=\""+xml_esc(text)+"\""
     " local:BindingProxy.A=\"/ForzaUI;component/Textures/Anthem/Icons/Titles/Options.png\">"+
     vis_style("ContentControl",group)+"</ContentControl>\n"; };
 title("INSTALLED MODS",0);
 for(size_t i=0;i<mods.size();i++) title("SETTINGS / "+mods[i].display,(int)i+1);
 auto dataitem=[&](const std::string& key,const std::string& head,const std::string& desc){
   items+="            <local:TileMenuDataItem x:Key=\""+key+"\" Heading=\""+xml_esc(head)+
     "\" Description=\""+xml_esc(desc)+"\" />\n"; };
 // 5.1.8 row kinds. Every row is named for focus restore:
 // ModsRow_<group>_<prop>, except group0/prop0 which keeps the
 // vanilla FirstItem name (page FocusManager + slot148 recipe).
 // prop == selection index in every view by construction.
 auto row_name=[&](int prop,int group){
   return (group==0&&prop==0)?std::string("FirstItem")
     :"ModsRow_"+std::to_string(group)+"_"+std::to_string(prop); };
 auto row=[&](const std::string& label,const std::string& tag,int prop,int group){
   // On/off spinner. Literal Label: shipped precedent in
   // A_DebugThumbnailEditor (5.0.2 audit).
   rows+="                                        <local:SpinnerControl Label=\""+xml_esc(label)+"\" Tag=\"{StaticResource "+tag+"}\" SelectedIndex=\"{Binding "+kRowProps[prop]+
     "}\" ItemsSource=\"{Binding OnOffOptions}\" x:Name=\""+row_name(prop,group)+"\">"+
     vis_style("SpinnerControl",group)+"</local:SpinnerControl>\n"; };
 // Enter-only row (Installed/Updates/About/Link): no
 // SelectedIndex/ItemsSource binding, inline template copied
 // from vanilla A_Style_SpinnerControl_Default_Internal minus
 // SpinnerContainer/arrows/item text, so no On/Off is shown and
 // left/right does nothing. A is handled at page slot182.
 auto row_enter=[&](const std::string& label,const std::string& tag,int prop,int group){
   std::string tmpl=
     "<Setter Property=\"Template\"><Setter.Value>"
     "<ControlTemplate TargetType=\"local:SpinnerControl\">"
     "<Grid VerticalAlignment=\"Center\" Margin=\"{DynamicResource A_Thickness_SpinnerMargin_Dynamic}\">"
     "<Grid.ColumnDefinitions><ColumnDefinition Width=\"*\"/>"
     "<ColumnDefinition Width=\"{DynamicResource A_GridLength_SpinnerWidth}\"/></Grid.ColumnDefinitions>"
     "<Grid Grid.Column=\"0\">"
     "<local:FZTextBlock x:Name=\"FZTextBlock_SpinnerLabelText\" "
     "Text=\"{Binding Label, RelativeSource={RelativeSource TemplatedParent}, Converter={StaticResource A_StringToUpper}}\" "
     "Style=\"{DynamicResource A_Style_FZTextBlock_SpinnerTitle_Dynamic}\" HorizontalAlignment=\"Left\"/>"
     "</Grid></Grid>"
     "<ControlTemplate.Triggers>"
     "<Trigger Property=\"IsKeyboardFocusWithin\" Value=\"True\">"
     "<Setter Property=\"Color\" TargetName=\"FZTextBlock_SpinnerLabelText\" "
     "Value=\"{StaticResource A_Color_TextMenu_Text_Highlighted}\"/></Trigger>"
     "</ControlTemplate.Triggers></ControlTemplate></Setter.Value></Setter>";
   rows+="                                        <local:SpinnerControl Label=\""+xml_esc(label)+"\" Tag=\"{StaticResource "+tag+
     "}\" x:Name=\""+row_name(prop,group)+"\">"+
     vis_style("SpinnerControl",group,tmpl)+"</local:SpinnerControl>\n"; };
 // Slider row (type 1): vanilla HUDOptions DriftHead form --
 // int descriptor from the same pool, Identity converter (already
 // a page resource in the template), slider InItemsList style,
 // literal BindingProxy.A label (style default is Tag.Heading,
 // whose literal path is dead), BindingProxy.B plain number.
 auto row_slider=[&](const std::string& label,const std::string& tag,int prop,int group,
                     const PageSetting& s){
   std::string extra=
     "<Setter Property=\"local:BindingProxy.B\" Value=\"{Binding Value, "
     "RelativeSource={RelativeSource Self}, Converter={StaticResource "
     "A_NumUnitConverter_NoUnit_0dp}}\"/>";
   rows+="                                        <Slider Value=\"{Binding "+std::string(kRowProps[prop])+
     ", Converter={StaticResource A_Converter_Identity}}\" Tag=\"{StaticResource "+tag+
     "}\" x:Name=\""+row_name(prop,group)+
     "\" Minimum=\""+std::to_string(s.min_v)+"\" Maximum=\""+std::to_string(s.max_v)+
     "\" SmallChange=\""+std::to_string(s.step)+"\" LargeChange=\"0\" TickFrequency=\""+
     std::to_string(s.step)+"\" IsSnapToTickEnabled=\"True\" local:BindingProxy.A=\""+
     xml_esc(label)+"\">"+vis_style("Slider",group,extra)+"</Slider>\n"; };
 // Choice row (type 2): literal ArrayList ItemsSource of
 // System:String items, SelectedIndex on the row descriptor.
 // Failure mode if AVUI rejects the literal collection is an
 // empty row; the write clamp + log name it.
 auto row_choice=[&](const std::string& label,const std::string& tag,int prop,int group,
                     const PageSetting& s){
   std::string items_xml; size_t at=0;
   while(true){ size_t e=s.choices.find(';',at);
     std::string one=s.choices.substr(at,e==std::string::npos?e:e-at);
     if(!one.empty())items_xml+="<System:String>"+xml_esc(one)+"</System:String>";
     if(e==std::string::npos)break; at=e+1; }
   if(items_xml.empty()){ plat_log("mods page choice row %s has no choices, rendering on/off\n",label.c_str());
     row(label,tag,prop,group); return; }
   rows+="                                        <local:SpinnerControl Label=\""+xml_esc(label)+"\" Tag=\"{StaticResource "+tag+"}\" SelectedIndex=\"{Binding "+kRowProps[prop]+
     "}\" x:Name=\""+row_name(prop,group)+"\">"+
     "<local:SpinnerControl.ItemsSource><Collections:ArrayList>"+items_xml+
     "</Collections:ArrayList></local:SpinnerControl.ItemsSource>"+
     vis_style("SpinnerControl",group)+"</local:SpinnerControl>\n"; };
 // Dispatch by setting type; same emitter for settings + All.
 auto row_setting=[&](const std::string& label,const std::string& tag,int prop,int group,
                      const PageSetting& s){
   if(s.type==1)row_slider(label,tag,prop,group,s);
   else if(s.type==2)row_choice(label,tag,prop,group,s);
   else if(s.type==3)row_enter(label,tag,prop,group);
   else row(label,tag,prop,group); };
 for(size_t i=0;i<mods.size();i++){
   std::string tag="A_DataItem_Mod"+std::to_string(i);
   dataitem(tag,mods[i].display+" "+mods[i].version,mods[i].desc+" Press A for settings.");
   row_enter(mods[i].display+" "+mods[i].version,tag,(int)i,0); }
 for(size_t i=0;i<mods.size();i++){
   std::string tag="A_DataItem_Mod"+std::to_string(i)+"Enabled";
   dataitem(tag,"Enabled","Enable or disable "+mods[i].display+". Applies on next start.");
   row("Enabled",tag,0,(int)i+1);
   for(size_t j=0;j<mods[i].settings.size();j++){
     std::string stag="A_DataItem_Mod"+std::to_string(i)+"Set"+std::to_string(j);
     std::string lab=setting_label(mods[i],mods[i].settings[j]);
     dataitem(stag,lab,mods[i].display+" setting: "+lab+".");
     row_setting(lab,stag,(int)j+1,(int)i+1,mods[i].settings[j]); } }
 // 5.1.3: All settings / Updates / About views (FH3 MODS tab tiles).
 // Groups: 0 installed, 1..N settings, N+1 All, N+2 Updates, N+3 About,
 // bounded by the 14-descriptor vis pool (PartyPrivacy added, free in
 // template). Extra views beyond the pool are skipped and logged.
 int nmods=(int)mods.size();
 if(nmods+1<14){ title("ALL SETTINGS",nmods+1);
   int prop=0;
   for(size_t i=0;i<mods.size()&&prop<12;i++){
     std::string tag="A_DataItem_All"+std::to_string(prop);
     dataitem(tag,mods[i].display+": Enabled","Enable or disable "+mods[i].display+". Applies on next start.");
     row(mods[i].display+": Enabled",tag,prop,nmods+1); prop++;
     for(size_t j=0;j<mods[i].settings.size()&&prop<12;j++){
       std::string stag="A_DataItem_All"+std::to_string(prop);
       std::string lab=mods[i].display+": "+setting_label(mods[i],mods[i].settings[j]);
       dataitem(stag,lab,mods[i].display+" setting.");
       row_setting(lab,stag,prop,nmods+1,mods[i].settings[j]); prop++; } }
   plat_log("mods page All settings rows=%d (12 row-descriptor cap)\n",prop); }
 else plat_log("mods page All settings view skipped: %d mods over vis pool\n",nmods);
 if(nmods+2<14){ title("UPDATES",nmods+2);
   dataitem("A_DataItem_UpdCheck","Check for updates","Press A to check GitHub releases for the platform and mods.");
   row_enter("Check for updates","A_DataItem_UpdCheck",0,nmods+2);
   for(size_t i=0;i<mods.size()&&i+1<12;i++){
     std::string tag="A_DataItem_Upd"+std::to_string(i);
     dataitem(tag,mods[i].display+" "+mods[i].version,"Installed version of "+mods[i].display+".");
     row_enter(mods[i].display+" "+mods[i].version,tag,(int)i+1,nmods+2); } }
 else plat_log("mods page Updates view skipped: %d mods over vis pool\n",nmods);
 if(nmods+3<14){ title("ABOUT",nmods+3);
   const char* about[][2]={{"FH4 Mod Platform","Native mod platform for Forza Horizon 4, port of the FH3 Mod Platform."},
     {"API version 2","Mods link the platform API: register, settings rows, SQL, hooks, own pages."},
     {"Mods folder fh4-mods","Enable, disable and order mods in fh4-mods/mods.ini."},
     {"Log fh4-mods/platform.log","Every platform step logs there; the log names any failing step."}};
   for(int i=0;i<4;i++){ std::string tag="A_DataItem_About"+std::to_string(i);
     dataitem(tag,about[i][0],about[i][1]); row_enter(about[i][0],tag,i,nmods+3); } }
 else plat_log("mods page About view skipped: %d mods over vis pool\n",nmods);
 std::string xaml((const char*)kModsOptions,sizeof(kModsOptions));
 auto replace=[&](const char* marker,const std::string& with){
   size_t p=xaml.find(marker); if(p!=std::string::npos)xaml.replace(p,strlen(marker),with);
   else plat_log("mods page generate: marker %s MISSING\n",marker); };
 // 5.1.8: Collections xmlns for literal ArrayList choice rows.
 replace("xmlns:System=\"clr-namespace:System;assembly=mscorlib\"",
   "xmlns:System=\"clr-namespace:System;assembly=mscorlib\"\n      xmlns:Collections=\"clr-namespace:System.Collections;assembly=mscorlib\"");
 replace("<!--MODS_TITLES-->",titles);
 replace("<!--MODS_DATAITEMS-->",items);
 replace("<!--MODS_ROWS-->",rows);
 write_if_missing(mediapc+L"\\UI\\Scenes\\Anthem\\A_ModsOptions.xaml",
   (const unsigned char*)xaml.data(),xaml.size());
 plat_log("mods page generated OWN A_ModsOptions.xaml: %d mods, xaml %d bytes\n",(int)mods.size(),(int)xaml.size());
}
// ---- Own page registration (proven 4.9.0 Mods page, generalized 5.0.0) ----
// Own AVUI type + scene id (>453) + behavior + own transitions. No
// HUD/Extras page stolen. Pages are declared in fh4-mods/pages.txt
// (name|scene_id|behavior|type|transition|back_transition) because
// registration must beat stateflow parse, long before mods load; the
// Mods page is always declared first. Full recipe: docs/api.md.
static unsigned char* g_own_base;
struct OwnTrans{ void* vt; unsigned id; unsigned pad; char buf[16]; unsigned long long len; unsigned long long cap; unsigned dword30; unsigned pad2; };
static void own_trans_init(OwnTrans* tr,void* vt,const char* name){
 memset(tr,0,sizeof(*tr)); tr->vt=vt; size_t n=strlen(name);
 memcpy(tr->buf,name,n+1); tr->len=n; tr->cap=15; }
struct OwnPage{
 std::string name,behavior,type_name,transition,back;
 int scene=0; int index=0;
 void* type=nullptr; void** page_vt=nullptr;
 unsigned char entry[0x28]={}; void* base_node[3]={}; void* b_vt[18]={};
 OwnTrans trans{}; OwnTrans trans_back{}; void* trans_vt[3]={};
 volatile LONG early=0, ab=0, registered=0;
};
static std::vector<OwnPage*> g_own_pages;
static volatile LONG g_own_manifest_read=0;
static OwnPage* own_page_by_scene(int id){
 for(auto* pg:g_own_pages) if(pg->scene==id) return pg; return nullptr; }
static void read_own_pages_manifest(){
 if(InterlockedCompareExchange(&g_own_manifest_read,1,0)!=0)return;
 auto add=[&](const std::string& name,int scene,const std::string& beh,
              const std::string& type,const std::string& tr,const std::string& back){
   if((int)g_own_pages.size()>=4){ plat_log("own page %s over 4-page cap, skipped\n",name.c_str()); return; }
   if(scene<=453){ plat_log("own page %s scene %d <=453 rejected (vanilla switch range)\n",name.c_str(),scene); return; }
   OwnPage* pg=new OwnPage(); pg->name=name; pg->scene=scene; pg->behavior=beh;
   pg->type_name=type; pg->transition=tr; pg->back=back; pg->index=(int)g_own_pages.size();
   g_own_pages.push_back(pg);
   plat_log("own page declared: %s scene=%d behavior=%s type=%s transition=%s back=%s\n",
     name.c_str(),scene,beh.c_str(),type.c_str(),tr.c_str(),back.c_str()); };
 add("ModsOptions",1000,"UIPageModsOptions","ModsOptions","mods_page","back");
 FILE* f=_wfopen((g_mods_dir+L"\\pages.txt").c_str(),L"r");
 if(!f){ plat_log("own pages: no pages.txt, Mods page only\n"); return; }
 char line[512];
 while(fgets(line,sizeof(line),f)){ std::string t=line;
  while(!t.empty()&&(t.back()=='\n'||t.back()=='\r'||t.back()==' '))t.pop_back();
  if(t.empty()||t[0]=='#'||t[0]==';')continue;
  std::vector<std::string> p; size_t at=0;
  while(true){size_t e=t.find('|',at);p.push_back(t.substr(at,e==std::string::npos?e:e-at));
    if(e==std::string::npos)break;at=e+1;}
  if(p.size()<6){ plat_log("own pages: bad line skipped: %s\n",t.c_str()); continue; }
  if(p[0]=="ModsOptions")continue;
  add(p[0],atoi(p[1].c_str()),p[2],p[3],p[4],p[5]); }
 fclose(f);
}
extern "C" __declspec(dllexport) int FH4PlatformDeclareOwnPage(
    const char* name,int scene_id,const char* behavior,const char* type_name,
    const char* transition,const char* back_transition){
 // Manifest-driven registration already ran by mod-init time; a late
 // declaration cannot beat stateflow parse. Log honestly, do not fake it.
 plat_log("FH4PlatformDeclareOwnPage(%s,%d) called late: declare in fh4-mods/pages.txt instead, not registered\n",
   name?name:"?",scene_id);
 (void)behavior;(void)type_name;(void)transition;(void)back_transition;
 return 0;
}
template<int N> static void* own_gettype(){ return g_own_pages[N]->type; }
template<int N> static void* own_trans_type(){ return g_own_pages[N]->type; }
// Page vt copied at registration, BEFORE modscommand/platform hooks HUD
// vt slots 176/182 in the static table. Refresh those two slots from the
// static HUD vt at page creation (DataSource capture, B handling).
static void refresh_own_page_vt(OwnPage* pg){
 if(!pg->page_vt||!g_own_base)return;
 void** hud=(void**)(g_own_base+0x508C950);
 if(pg->page_vt[176]!=hud[176]||pg->page_vt[177]!=hud[177]||pg->page_vt[182]!=hud[182]){
   plat_log("own page %s vt refresh slot176 %p->%p slot177 %p->%p slot182 %p->%p\n",pg->name.c_str(),
     pg->page_vt[176],hud[176],pg->page_vt[177],hud[177],pg->page_vt[182],hud[182]);
   pg->page_vt[176]=hud[176]; pg->page_vt[177]=hud[177]; pg->page_vt[182]=hud[182]; }
}
template<int N> static void* own_page_factory(void** out){
 OwnPage* pg=g_own_pages[N];
 plat_log("own page factory ENTER %s out=%p\n",pg->name.c_str(),(void*)out);
 typedef void* (*FactoryFn)(void**);
 void* ret=((FactoryFn)(g_own_base+0x1C4FC90))(out);
 void* page=out?*out:nullptr;
 refresh_own_page_vt(pg);
 if(page&&pg->page_vt){ *(void**)page=(void*)pg->page_vt; }
 plat_log("own page factory: %s ret=%p page=%p vt=%p type=%p\n",pg->name.c_str(),ret,page,(void*)pg->page_vt,pg->type);
 return ret;
}
// Scene descriptor: manager slot5 switch covers ids 1..453 only; a new
// id gets a zeroed descriptor and UI slot68 calls creator +0x50
// unconditionally (call to 0, 4.8.8 crash). Wrap slot5, fill our ids.
template<int N> static void* own_scene_creator(void** out);
static void* fill_own_descriptor(OwnPage* pg,void* desc){
 if(!g_own_base)g_own_base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void* (*NarrowAssignFn)(void*,const char*,unsigned long long);
 typedef void* (*WideAssignFn)(void*,const wchar_t*,unsigned long long);
 memset(desc,0,0x78);
 *(unsigned*)desc=(unsigned)pg->scene;
 *(unsigned long long*)((char*)desc+0x20)=15;
 *(unsigned long long*)((char*)desc+0x40)=7;
 *(unsigned long long*)((char*)desc+0x70)=15;
 ((NarrowAssignFn)(g_own_base+0x2C7EE0))((char*)desc+0x08,pg->type_name.c_str(),pg->type_name.size());
 std::wstring path=L"Anthem\\A_"+std::wstring(pg->name.begin(),pg->name.end());
 ((WideAssignFn)(g_own_base+0x3A8890))((char*)desc+0x28,path.c_str(),path.size());
 void* type=pg->type?pg->type:(void*)(g_own_base+0x7F0BB30);
 if(!pg->type)plat_log("own descriptor %s: type not ready, HUD type fallback %p\n",pg->name.c_str(),type);
 *(void**)((char*)desc+0x48)=type;
 static void* creators[4]={(void*)own_scene_creator<0>,(void*)own_scene_creator<1>,
                           (void*)own_scene_creator<2>,(void*)own_scene_creator<3>};
 *(void**)((char*)desc+0x50)=creators[pg->index];
 return desc;
}
template<int N> static void* own_scene_creator(void** out){
 OwnPage* pg=g_own_pages[N];
 plat_log("own scene creator ENTER %s out=%p\n",pg->name.c_str(),(void*)out);
 if(!g_own_base)g_own_base=(unsigned char*)GetModuleHandleW(nullptr);
 unsigned char* base=g_own_base;
 typedef void* (*AllocFn)(unsigned long long,void*);
 typedef void* (*CtorFn)(void*);
 typedef void* (*NarrowAssignFn)(void*,const char*,unsigned long long);
 typedef void* (*WideAssignFn)(void*,const wchar_t*,unsigned long long);
 typedef void (*DtorFn)(void*);
 void* type=pg->type?pg->type:(void*)(base+0x7F0BB30);
 void* page=((AllocFn)(base+0x3B2B1F0))(0x400,type);
 if(!page){ plat_log("own scene creator %s: alloc 0x400 FAILED\n",pg->name.c_str());
   if(out)*out=nullptr; return out; }
 ((CtorFn)(base+0x1C57500))(page);
 refresh_own_page_vt(pg);
 if(pg->page_vt)*(void**)page=(void*)pg->page_vt;
 else plat_log("own scene creator %s: page_vt not ready, keeping HUD vt\n",pg->name.c_str());
 unsigned char desc[0x78]; fill_own_descriptor(pg,desc);
 *(unsigned*)((char*)page+0x198)=*(unsigned*)desc;
 { unsigned long long len=*(unsigned long long*)(desc+0x18);
   const char* src=*(unsigned long long*)(desc+0x20)>=0x10?*(const char**)(desc+0x08):(const char*)(desc+0x08);
   ((NarrowAssignFn)(base+0x2C7EE0))((char*)page+0x1A0,src,len); }
 { unsigned long long len=*(unsigned long long*)(desc+0x38);
   const wchar_t* src=*(unsigned long long*)(desc+0x40)>=8?*(const wchar_t**)(desc+0x28):(const wchar_t*)(desc+0x28);
   ((WideAssignFn)(base+0x3A8890))((char*)page+0x1C0,src,len); }
 *(void**)((char*)page+0x1E0)=*(void**)(desc+0x48);
 *(void**)((char*)page+0x1E8)=*(void**)(desc+0x50);
 { unsigned long long len=*(unsigned long long*)(desc+0x68);
   const char* src=*(unsigned long long*)(desc+0x70)>=0x10?*(const char**)(desc+0x58):(const char*)(desc+0x58);
   ((NarrowAssignFn)(base+0x2C7EE0))((char*)page+0x1F0,src,len); }
 ((DtorFn)(base+0x2C7E30))(desc+0x58);
 ((DtorFn)(base+0x3A87C0))(desc+0x28);
 ((DtorFn)(base+0x2C7E30))(desc+0x08);
 if(out)*out=page;
 *(int*)((char*)page+8)+=1;
 if(--*(int*)((char*)page+8)==0)((void(*)(void*))(base+0x4B0570))(page);
 plat_log("own scene creator: %s page=%p vt=%p type=%p scene=%d\n",pg->name.c_str(),page,*(void**)page,type,pg->scene);
 return out;
}
typedef void* (*SceneDescFn)(void*,void*,int);
static SceneDescFn g_mgr_slot5_orig=nullptr;
static void* own_scene_desc_wrapper(void* mgr,void* desc,int id){
 OwnPage* pg=desc?own_page_by_scene(id):nullptr;
 if(pg){
   plat_log("own scene descriptor wrapper ENTER mgr=%p desc=%p id=%d page=%s\n",mgr,desc,id,pg->name.c_str());
   fill_own_descriptor(pg,desc);
   plat_log("own scene descriptor filled: id=%u name=%s type=%p creator=%p\n",
     *(unsigned*)desc,(const char*)((char*)desc+8),
     *(void**)((char*)desc+0x48),*(void**)((char*)desc+0x50));
   return desc;
 }
 return g_mgr_slot5_orig(mgr,desc,id);
}
static bool readable_ptr(const void* p,size_t n){
 if(!p)return false;
 MEMORY_BASIC_INFORMATION mbi;
 if(!VirtualQuery(p,&mbi,sizeof(mbi)))return false;
 if(mbi.State!=MEM_COMMIT)return false;
 if(mbi.Protect&(PAGE_NOACCESS|PAGE_GUARD))return false;
 return (const char*)p+n<=(const char*)mbi.BaseAddress+mbi.RegionSize;
}
static DWORD WINAPI mgr_hook_thread(LPVOID){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 if(!g_own_base)g_own_base=base;
 plat_log("mgr hook waiting UI singleton 0x806E348 / manager [UI+0x68] (no game calls)\n");
 int mismatch_logged=0;
 for(int i=0;i<9600;i++){
  void* ui=*(void* volatile*)(base+0x806E348);
  void* mgr=nullptr;
  if(readable_ptr(ui,0x70))mgr=*(void**)((char*)ui+0x68);
  if(readable_ptr(mgr,8)){
   void** vt=*(void***)mgr;
   if(readable_ptr(vt,9*sizeof(void*))){
    if(vt[5]==(void*)own_scene_desc_wrapper){
     plat_log("mgr hook already installed mgr=%p vt=%p\n",mgr,(void*)vt); return 0; }
    if(vt[5]==(void*)(base+0x174D770)){
     void** copy=(void**)VirtualAlloc(nullptr,9*sizeof(void*),MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
     if(!copy){ plat_log("mgr hook VirtualAlloc FAILED err=%lu, skipped\n",GetLastError()); return 0; }
     memcpy(copy,vt,9*sizeof(void*));
     g_mgr_slot5_orig=(SceneDescFn)vt[5];
     copy[5]=(void*)own_scene_desc_wrapper;
     InterlockedExchangePointer((void* volatile*)mgr,copy);
     plat_log("mgr hook installed after %dms ui=%p mgr=%p orig_vt=%p (static 0x4EEB708=%p match=%d) copy_vt=%p slot5 orig=%p wrapper=%p\n",
       i*25,ui,mgr,(void*)vt,(void*)(base+0x4EEB708),vt==(void**)(base+0x4EEB708),
       (void*)copy,(void*)g_mgr_slot5_orig,(void*)own_scene_desc_wrapper);
     set_stage("platform","mgr-slot5-hooked");
     return 0;
    }
    if(!mismatch_logged){ mismatch_logged=1;
     plat_log("mgr hook: manager vt slot5 mismatch mgr=%p vt=%p slot5=%p expected=%p, still waiting\n",
       mgr,(void*)vt,vt[5],(void*)(base+0x174D770)); }
   }
  }
  if(i%400==399)plat_log("mgr hook still waiting %ds ui=%p mgr=%p\n",(i+1)*25/1000,ui,mgr);
  Sleep(25);
 }
 plat_log("mgr hook TIMEOUT 240s, skipped, game continues vanilla\n");
 return 0;
}
static void register_transition(void* type,OwnTrans* tr,const char* label){
 typedef void* (*RegFn)(); typedef void* (*FindFn)(void*,void*,void**,void*);
 // Insert 0x17706B0 takes FIVE args; 5th (stack) is the new tree node
 // itself (vanilla 0x15D750). Omitting it corrupts the registry tree.
 typedef void* (*InsertFn)(void*,void**,void*,void*,void*); typedef void (*PushFn)(void*,void**);
 void* reg=((RegFn)(g_own_base+0x177BED0))();
 void* key=type; void* keyptr=&key; void* out=nullptr; void* node=nullptr;
 void* head=*(void**)reg; void* cur=*(void**)((char*)head+8); void* found=head;
 while(!*(unsigned char*)((char*)cur+0x19)){
   if(*(void**)((char*)cur+0x20)<type){ cur=*(void**)((char*)cur+0x10); }
   else { found=cur; cur=*(void**)cur; } }
 if(found!=head && type>=*(void**)((char*)found+0x20)) node=found;
 if(!node){
   void* tmp=((FindFn)(g_own_base+0x1A94580))(reg,g_own_base+0x50CBC1F,&keyptr,&out);
   void* out2=nullptr;
   ((InsertFn)(g_own_base+0x17706B0))(reg,&out2,found,(char*)tmp+0x20,tmp);
   node=out2;
   plat_log("transition registry: new node for %s type=%p node=%p\n",label,type,node);
 }
 if(!node || *(void**)((char*)node+0x20)!=type){
   plat_log("transition registry: NODE KEY MISMATCH %s type=%p node=%p node_key=%p, push aborted\n",label,type,node,node?*(void**)((char*)node+0x20):nullptr);
   return; }
 void* trptr=tr;
 ((PushFn)(g_own_base+0x1A955F0))((char*)node+0x28,&trptr);
 plat_log("transition registered %s type=%p struct=%p node=%p node_key=%p name=%s len=%llu cap=%llu\n",label,type,(void*)tr,node,node?*(void**)((char*)node+0x20):nullptr,tr->buf,tr->len,tr->cap);
}
template<int N> static void* own_b_factory(void* b,void* out,void* node){
 OwnPage* pg=g_own_pages[N];
 plat_log("own behavior factory ENTER %s b=%p out=%p node=%p b30=%u node60=%u\n",pg->name.c_str(),b,out,node,
   b?*(unsigned*)((char*)b+0x30):0,node?*(unsigned*)((char*)node+0x60):0);
 if(*(unsigned*)((char*)b+0x30)!=*(unsigned*)((char*)node+0x60)) goto fail;
 { typedef int (*CheckFn)(void*); if(!((CheckFn)(g_own_base+0x3737B0))(node)) goto fail; }
 { typedef void* (*AllocFn)(unsigned long long); typedef void* (*CtorFn)(void*,int);
   void* inst=((AllocFn)(g_own_base+0x27B2780))(0x140);
   if(inst){ ((CtorFn)(g_own_base+0x2673400))(inst,pg->scene);
     *(void**)inst=g_own_base+0x52BF688; }
   unsigned char tmp[32]={}; *(void**)tmp=(void*)pg->entry;
   typedef void* (*Alloc2Fn)(unsigned long long); typedef void (*AttachFn)(void*,void*);
   void* rcobj=((Alloc2Fn)(g_own_base+0x27B2780))(0x20);
   if(rcobj){ ((void(*)(void*,void*))(g_own_base+0x3FC5990))(rcobj,inst);
     *(void**)rcobj=g_own_base+0x52B7A90;
     void** rcvt=*(void***)rcobj; ((void(*)(void*))rcvt[2])(rcobj); }
   *(void**)(tmp+8)=rcobj;
   ((void(*)(void*))(g_own_base+0x3FC8FC0))(tmp);
   ((AttachFn)(g_own_base+0x3FC57A0))(out,tmp);
   void* rc=*(void**)(tmp+8);
   plat_log("own behavior factory: %s inst=%p scene=%d\n",pg->name.c_str(),inst,pg->scene);
   if(rc){ void** vt=*(void***)rc; ((void(*)(void*))vt[3])(rc); }
   return out; }
fail:
 plat_log("own behavior factory FAILED check %s b=%p node=%p\n",pg->name.c_str(),b,node);
 ((void(*)(void*))(g_own_base+0x3FC58C0))(out); return out;
}
static void attach_own_ab(OwnPage* pg,void* type_obj){
 if(!type_obj||InterlockedCompareExchange(&pg->ab,1,0)!=0)return;
 unsigned char* base=g_own_base;
 typedef void* (*AllocFn)(unsigned long long);
 void* a=((AllocFn)(base+0x27B2780))(0x30);
 if(a)memset(a,0,0x30);
 ((void(*)(void*))(base+0x35BF60))(a); *(void**)a=base+0x52BBA58;
 ((void(*)(void*,void*))(base+0x3FFCB50))(type_obj,a);
 memcpy(pg->b_vt,base+0x52A23F8,sizeof(pg->b_vt));
 static void* factories[4]={(void*)own_b_factory<0>,(void*)own_b_factory<1>,
                            (void*)own_b_factory<2>,(void*)own_b_factory<3>};
 pg->b_vt[1]=factories[pg->index];
 void* b=((AllocFn)(base+0x27B2780))(0x38);
 ((void(*)(void*,int))(base+0x3FF1790))(b,0); *(void**)b=(void*)pg->b_vt;
 ((void(*)(void*,void*))(base+0x3FFC030))(type_obj,b);
 plat_log("own A/B attached early %s type_obj=%p A=%p B=%p Bvt=%p\n",pg->name.c_str(),type_obj,a,b,(void*)pg->b_vt);
}
// Behavior registration must beat stateflow parse. NO game calls while
// waiting: poll memory only until the registry static is initialized
// (guard epoch <0, head nonzero), then register on the static object,
// never via its getter (races MSVC static init, game never starts).
// Entry+0 base-node {0, GameStateBehavior entry, type_obj} or parse
// silently drops the behavior (invisible page). A/B attach immediately.
static void register_own_behavior_early(OwnPage* pg){
 if(InterlockedCompareExchange(&pg->early,1,0)!=0)return;
 g_own_base=(unsigned char*)GetModuleHandleW(nullptr);
 unsigned char* base=g_own_base;
 plat_log("own early behavior waiting registry static guard/head (no game calls) %s\n",pg->name.c_str());
 for(int i=0;i<4800;i++){
  int guard=*(volatile int*)(base+0x80D2E30);
  void* head=*(void* volatile*)(base+0x80D2E20);
  if(guard<0 && head){
   plat_log("own early behavior registry ready after %dms guard=%d head=%p %s\n",i*5,guard,head,pg->name.c_str());
   memset(pg->entry,0,sizeof(pg->entry));
   *(int*)(pg->entry+0x18)=4;
   typedef void (*RegisterFn)(void*,const char*,void*);
   plat_log("own early behavior registering %s entry=%p\n",pg->behavior.c_str(),(void*)pg->entry);
   ((RegisterFn)(base+0x3FC87C0))(base+0x80D2E20,pg->behavior.c_str(),pg->entry);
   plat_log("own early behavior registered, making type_obj %s\n",pg->name.c_str());
   typedef void* (*MakeTypeFn)(void*);
   void* type_obj=((MakeTypeFn)(base+0x4004030))(pg->entry);
   *(void**)(pg->entry+0x10)=type_obj;
   pg->base_node[0]=nullptr; pg->base_node[1]=base+0x7E806E8;
   pg->base_node[2]=type_obj; *(void**)pg->entry=(void*)pg->base_node;
   plat_log("own early behavior type_obj=%p base_node=%p base_entry=%p %s\n",type_obj,(void*)pg->base_node,pg->base_node[1],pg->name.c_str());
   attach_own_ab(pg,type_obj);
   return;
  }
  if(i%1000==0 && i) plat_log("own early behavior still waiting %dms guard=%d head=%p %s\n",i*5,guard,head,pg->name.c_str());
  Sleep(5);
 }
 plat_log("own early behavior TIMEOUT 24s, skipped, game continues vanilla %s\n",pg->name.c_str());
}
static void register_own_page(OwnPage* pg){
 if(InterlockedCompareExchange(&pg->registered,1,0)!=0)return;
 g_own_base=(unsigned char*)GetModuleHandleW(nullptr);
 unsigned char* base=g_own_base;
 pg->type=calloc(1,0xA0); memcpy(pg->type,base+0x7F0BB30,0xA0);
 *(const char**)((char*)pg->type+0x90)=pg->type_name.c_str();
 static void* factories[4]={(void*)own_page_factory<0>,(void*)own_page_factory<1>,
                            (void*)own_page_factory<2>,(void*)own_page_factory<3>};
 static void* gettypes[4]={(void*)own_gettype<0>,(void*)own_gettype<1>,
                           (void*)own_gettype<2>,(void*)own_gettype<3>};
 *(void**)((char*)pg->type+0x70)=factories[pg->index];
 *(void**)((char*)pg->type+0x40)=nullptr;
 pg->page_vt=(void**)malloc(196*sizeof(void*));
 memcpy(pg->page_vt,base+0x508C950,196*sizeof(void*));
 pg->page_vt[3]=gettypes[pg->index];
 { typedef void* (*BaseFn)(int); typedef void (*RegTypeFn)(void*,const char*,void*,int,int,int);
   void* basetype=((BaseFn)(base+0x1B16150))(0);
   plat_log("own step1 type register: %s type=%p base=%p factory=%p\n",pg->name.c_str(),pg->type,basetype,factories[pg->index]);
   ((RegTypeFn)(base+0x3B64EB0))(pg->type,pg->type_name.c_str(),basetype,0,0,0);
   // Register zeroes inheritance bitset/depth; finalize already ran at
   // static-init time. Re-run it or IsAssignableFrom rejects the type,
   // XAML loader nulls root, GetType(null) crashes (4.8.9).
   plat_log("own type bitset before finalize: %s %llX %llX depth=%u\n",pg->name.c_str(),
     *(unsigned long long*)((char*)pg->type+0x20),
     *(unsigned long long*)((char*)pg->type+0x28),
     (unsigned)*(unsigned char*)((char*)pg->type+0x30));
   ((void(*)(void*))(base+0x3B73FF0))(basetype);
   plat_log("own type bitset after finalize: %s %llX %llX depth=%u (HUD %llX %llX depth=%u)\n",pg->name.c_str(),
     *(unsigned long long*)((char*)pg->type+0x20),
     *(unsigned long long*)((char*)pg->type+0x28),
     (unsigned)*(unsigned char*)((char*)pg->type+0x30),
     *(unsigned long long*)(base+0x7F0BB30+0x20),
     *(unsigned long long*)(base+0x7F0BB30+0x28),
     (unsigned)*(unsigned char*)(base+0x7F0BB30+0x30)); }
 { typedef void* (*MapFn)(); typedef void** (*InsertFn)(void*,int*);
   void* map=((MapFn)(base+0x1777F60))(); int id=pg->scene;
   void** slot=((InsertFn)(base+0x1773F20))(map,&id);
   plat_log("own step2 scene map: %s map=%p id=%d slot=%p old=%p\n",pg->name.c_str(),map,pg->scene,(void*)slot,slot?*slot:nullptr);
   if(slot)*slot=pg->type; }
 { void* type_obj=*(void**)(pg->entry+0x10);
   if(!type_obj){
     plat_log("own step3 behavior NOT early-registered, registering late (page may not open, no crash) %s\n",pg->name.c_str());
     memset(pg->entry,0,sizeof(pg->entry));
     *(int*)(pg->entry+0x18)=4;
     typedef void (*RegisterFn)(void*,const char*,void*);
     ((RegisterFn)(base+0x3FC87C0))(base+0x80D2E20,pg->behavior.c_str(),pg->entry);
     typedef void* (*MakeTypeFn)(void*);
     type_obj=((MakeTypeFn)(base+0x4004030))(pg->entry);
     *(void**)(pg->entry+0x10)=type_obj;
     plat_log("own step3 late behavior registered type_obj=%p %s\n",type_obj,pg->name.c_str());
   }
   if(!type_obj){ plat_log("own step3 type_obj still null, skipping A/B attach %s\n",pg->name.c_str()); }
   else { if(!*(void**)pg->entry){ pg->base_node[0]=nullptr;
     pg->base_node[1]=base+0x7E806E8; pg->base_node[2]=type_obj;
     *(void**)pg->entry=(void*)pg->base_node; }
     attach_own_ab(pg,type_obj);
     plat_log("own step4 behavior type_obj=%p base_node=%p %s\n",type_obj,*(void**)pg->entry,pg->name.c_str()); } }
 own_trans_init(&pg->trans,base+0x50CBC88,pg->transition.c_str());
 register_transition(base+0x7F1C2E0,&pg->trans,pg->transition.c_str());
 static void* transtypes[4]={(void*)own_trans_type<0>,(void*)own_trans_type<1>,
                             (void*)own_trans_type<2>,(void*)own_trans_type<3>};
 pg->trans_vt[0]=transtypes[pg->index];
 pg->trans_vt[1]=base+0x1D46C50; pg->trans_vt[2]=base+0x1D46C70;
 own_trans_init(&pg->trans_back,(void*)pg->trans_vt,pg->back.c_str());
 // 5.1.7: do NOT register an own "back" transition. Vanilla back is
 // registered under ForzaSceneWithBack (0x7F0AFD0, struct 0x7F0AF98)
 // and inherited by every options page. Registering a second "back"
 // under pg->type put an unbound duplicate first in the behavior
 // instance transition vector (ctor 0x2673400 collects own type
 // first); slot14 poll 0x263E5F0 first-match fired the unbound own
 // element, 0x4127940 no-oped, queue cleared, page stayed (log
 // 18:17:04 queue 0->1, view=-1 wedged). Inherited element is the
 // only "back" now, exactly like HUD.
 if(pg->back=="back") plat_log("own back transition: inherited ForzaSceneWithBack back, own duplicate NOT registered %s\n",pg->name.c_str());
 else register_transition(pg->type,&pg->trans_back,pg->back.c_str());
 plat_log("OWN page registered: %s behavior=%s scene=%d type=%p\n",pg->name.c_str(),pg->behavior.c_str(),pg->scene,pg->type);
 set_stage("platform","own-page-registered");
}
static DWORD WINAPI own_register_thread(LPVOID){
 read_own_pages_manifest();
 for(auto* pg:g_own_pages) register_own_behavior_early(pg);
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 for(int i=0;i<4800;i++){
  void* tname=*(void**)(base+0x7F0BB30+0x90); void* tfac=*(void**)(base+0x7F0BB30+0x70);
  if(tname&&tfac){
   plat_log("own register gate open after %dms type_name=%p factory=%p\n",i*25,tname,tfac);
   for(auto* pg:g_own_pages) register_own_page(pg);
   return 0; }
  if(i%200==0) plat_log("own register waiting %dms type_name=%p factory=%p\n",i*25,tname,tfac);
  Sleep(25);
 }
 plat_log("own register gate TIMEOUT 120s, skipped, game continues vanilla\n");
 return 0;
}
static DWORD WINAPI mediapc_thread(LPVOID){ set_stage("platform","mediapc-gen-start");
 std::wstring m=g_dir+L"\\mediapc"; ensure_dir(m);
 ensure_dir(m+L"\\UI"); ensure_dir(m+L"\\UI\\Scenes"); ensure_dir(m+L"\\UI\\Scenes\\Anthem"); ensure_dir(m+L"\\stateflow");
 // 4.8.5: OWN Mods page. PauseMenu (Mods tile/tab) + A_ModsOptions (own
 // scene) + own stateflow entries. HUD XAML override from <=4.7.2 deleted
 // so the real HUD page is vanilla again.
 // Delete stale borrowed files from earlier packages so they cannot load.
 {
  const wchar_t* stale[]={L"A_PauseOptions.xaml",L"A_AudioOptions.xaml",L"A_AssistOptions.xaml",
   L"A_AccessibilityOptions.xaml",L"A_VideoOptions.xaml",L"A_PCVideoOptions.xaml",
   L"A_AdvancedControllerOptions.xaml",L"A_OnlineEventOptions.xaml",L"A_GameOptions.xaml"};
  for(auto s:stale){ std::wstring p=m+L"\\UI\\Scenes\\Anthem\\"+s;
   if(DeleteFileW(p.c_str())) plat_log("mediapc stale borrowed XAML deleted: %ls\n",s);
   else if(GetLastError()!=ERROR_FILE_NOT_FOUND) plat_log("mediapc stale borrowed XAML delete FAILED: %ls err=%lu\n",s,GetLastError()); }
 }
 write_if_missing(m+L"\\UI\\Scenes\\Anthem\\A_PauseMenu.xaml",kPauseMenu,sizeof(kPauseMenu));
 // 5.1.9: HUD & Gameplay with Speed/Power/Torque Unit rows under Units
 write_if_missing(m+L"\\UI\\Scenes\\Anthem\\A_HUDOptions.xaml",kHudOptions,sizeof(kHudOptions));
 generate_mods_page(m);
 // ForceSolo DISABLED in 4.2.4: both network stateflow overrides hung loading.
 // Default off, no override is ever written; stale files are deleted on startup.
 {
   std::wstring ini=g_dir+L"\\fh4-mods\\mods.ini";
   int solo=GetPrivateProfileIntW(L"platform",L"ForceSolo",0,ini.c_str());
   plat_log("force solo: %s (default OFF, overrides removed in 4.2.4)\n",solo?"ON-requested-but-ignored":"OFF");
   DeleteFileW((m+L"\\stateflow\\network_freeroam_states.xml").c_str());
   DeleteFileW((m+L"\\stateflow\\network_matchmaking.xml").c_str());
 }
 // 4.8.5: own stateflow entries only (show_mods_options + mods_page exit);
 // vanilla files plus those additions, nothing else changed.
 write_if_missing(m+L"\\stateflow\\pause.xml",kPauseStateflow,sizeof(kPauseStateflow));
 write_if_missing(m+L"\\stateflow\\ui_screens.xml",kUiScreensStateflow,sizeof(kUiScreensStateflow));
 plat_log("mediapc own stateflow written: pause.xml %d ui_screens.xml %d\n",(int)sizeof(kPauseStateflow),(int)sizeof(kUiScreensStateflow));
 g_mediapc_logged=0; log_mediapc_walk(m,L"",0);
 plat_log("mediapc file list end: %d files\n",g_mediapc_logged);
 set_stage("platform","mediapc-gen-end idle"); return 0;
}
static void hot_reload(){
 InterlockedExchange(&g_is_reloading,1);
 plat_log("hot reload (F9) requested\n");
 // 5.1.3: drop callback pointers into mod DLLs before unloading, or
 // the next hotkey/command/row-write calls freed code. 5.1.4: only
 // entries whose function pointer lives in a DLL that actually
 // unloads (has FH4ModShutdown) are dropped; a mod without shutdown
 // stays loaded and keeps its callbacks. Interfaces still clear
 // wholesale: the pointer may be heap, ownership is unprovable.
 // Reloaded mods re-register from FH4ModInit.
 { std::vector<HMODULE> unloading;
   for(auto&lm:g_loaded)
     if(GetProcAddress(lm.handle,"FH4ModShutdown")) unloading.push_back(lm.handle);
   auto in_unloading=[&](const void* p){
     if(!p)return true;
     MEMORY_BASIC_INFORMATION mbi;
     if(!VirtualQuery(p,&mbi,sizeof(mbi)))return true; // unprovable: drop
     for(HMODULE h:unloading) if((HMODULE)mbi.AllocationBase==h)return true;
     return false; };
   int hk0=(int)g_hotkeys.size(), cm0=(int)g_commands.size(),
       ifc=(int)g_interfaces.size(), rows_nulled=0;
   g_hotkeys.erase(std::remove_if(g_hotkeys.begin(),g_hotkeys.end(),
     [&](const Hotkey& h){ return in_unloading((const void*)h.cb); }),g_hotkeys.end());
   for(auto it=g_commands.begin();it!=g_commands.end();)
     if(in_unloading((const void*)it->second)) it=g_commands.erase(it); else ++it;
   g_interfaces.clear();
   for(auto&r:g_setting_rows) if(r.cb&&in_unloading((const void*)r.cb)){ r.cb=nullptr; rows_nulled++; }
   plat_log("hot reload registries: unloading=%d hotkeys %d->%d commands %d->%d interfaces cleared=%d row-callbacks nulled=%d\n",
     (int)unloading.size(),hk0,(int)g_hotkeys.size(),cm0,(int)g_commands.size(),ifc,rows_nulled);
   { std::vector<const wchar_t*> names;
     for(auto&lm:g_loaded)
       if(GetProcAddress(lm.handle,"FH4ModShutdown")) names.push_back(lm.dll.c_str());
     fh4_ds_hot_reload(unloading.data(),names.data(),(int)unloading.size()); } }
 for(auto &lm:g_loaded){
  auto shut=(void(*)())GetProcAddress(lm.handle,"FH4ModShutdown");
  if(!shut){plat_log("hot reload skipped (no FH4ModShutdown): %ls\n",lm.dll.c_str());continue;}
  shut(); FreeLibrary(lm.handle);
  std::wstring mp=g_mods_dir+L"\\"+lm.dll; lm.handle=LoadLibraryW(mp.c_str());
  plat_log("hot reload: %ls -> %s\n",lm.dll.c_str(),lm.handle?"ok":"FAILED");
  if(lm.handle){auto init=(void(*)(const char*))GetProcAddress(lm.handle,"FH4ModInit");
   if(init){char b[MAX_PATH];WideCharToMultiByte(CP_UTF8,0,g_mods_dir.c_str(),-1,b,MAX_PATH,nullptr,nullptr);init(b);}}
 }
 InterlockedExchange(&g_is_reloading,0);
}
// Update check (5.1.3): GitHub releases/latest per registered repo
// plus the platform repo, on a worker thread (never blocks the game).
// Result lands in fh4-mods/updates.txt and the log, per repo.
static std::string github_latest_tag(const std::string& repo){
 std::wstring path=L"/repos/"+std::wstring(repo.begin(),repo.end())+L"/releases/latest";
 HINTERNET ses=WinHttpOpen(L"FH4ModPlatform",WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
   WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0);
 if(!ses)return "";
 // 5.1.4: bounded waits (resolve/connect/send/receive ms) so a hung
 // network cannot stall the update thread forever.
 if(!WinHttpSetTimeouts(ses,5000,5000,5000,10000))
   plat_log("update check: WinHttpSetTimeouts FAILED err=%lu\n",GetLastError());
 HINTERNET con=WinHttpConnect(ses,L"api.github.com",INTERNET_DEFAULT_HTTPS_PORT,0);
 HINTERNET req=con?WinHttpOpenRequest(con,L"GET",path.c_str(),nullptr,
   WINHTTP_NO_REFERER,WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE):nullptr;
 std::string body;
 if(req&&WinHttpSendRequest(req,WINHTTP_NO_ADDITIONAL_HEADERS,0,
      WINHTTP_NO_REQUEST_DATA,0,0,0)&&WinHttpReceiveResponse(req,nullptr)){
   char buf[4096]; DWORD got=0;
   while(WinHttpReadData(req,buf,sizeof(buf),&got)&&got>0){ body.append(buf,got); got=0; }
 }
 if(req)WinHttpCloseHandle(req); if(con)WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
 size_t t=body.find("\"tag_name\""); if(t==std::string::npos)return "";
 size_t a=body.find('"',body.find(':',t)+1); if(a==std::string::npos)return "";
 size_t b=body.find('"',a+1); if(b==std::string::npos)return "";
 return body.substr(a+1,b-a-1);
}
static volatile LONG g_update_inflight=0; // 5.1.5: one check at a time
static DWORD WINAPI update_thread(LPVOID){
 struct Item{std::string name,version,repo;};
 std::vector<Item> items={{"FH4 Mod Platform",FH4PlatformVersion(),"Levilente/FH4_Mod_Platform"}};
 for(auto&m:g_mods_registered) if(!m.repo.empty()) items.push_back({m.name,m.version,m.repo});
 FILE*f=_wfopen((g_mods_dir+L"\\updates.txt").c_str(),L"w");
 for(auto&it:items){
   std::string tag=github_latest_tag(it.repo);
   if(tag.empty()){ plat_log("update check %s (%s): no release / network error\n",it.name.c_str(),it.repo.c_str());
     if(f)fprintf(f,"%s %s repo=%s latest=unknown\n",it.name.c_str(),it.version.c_str(),it.repo.c_str()); continue; }
   std::string latest=(!tag.empty()&&tag[0]=='v')?tag.substr(1):tag;
   bool newer=latest!=it.version;
   plat_log("update check %s: installed=%s latest=%s %s\n",it.name.c_str(),it.version.c_str(),latest.c_str(),
     newer?"UPDATE AVAILABLE":"up to date");
   if(f)fprintf(f,"%s %s repo=%s latest=%s %s\n",it.name.c_str(),it.version.c_str(),it.repo.c_str(),
     latest.c_str(),newer?"UPDATE AVAILABLE":"up to date");
 }
 if(f)fclose(f);
 plat_log("update check done: %d repos, fh4-mods/updates.txt\n",(int)items.size());
 InterlockedExchange(&g_update_inflight,0);
 return 0;
}
extern "C" __declspec(dllexport) void FH4PlatformCheckUpdates(){
 // 5.1.5: in-flight guard; a second press while a check runs logs
 // and returns instead of racing updates.txt / doubling requests.
 if(InterlockedCompareExchange(&g_update_inflight,1,0)!=0){
   plat_log("update check already in flight, second request ignored\n"); return; }
 plat_log("update check started (GitHub releases, worker thread)\n");
 HANDLE t=CreateThread(nullptr,0,update_thread,nullptr,0,nullptr);
 if(t)CloseHandle(t);
 else { InterlockedExchange(&g_update_inflight,0);
   plat_log("update check thread FAILED err=%lu\n",GetLastError()); }
}
extern "C" __declspec(dllexport) void FH4PlatformSaveSnapshot(){
 SYSTEMTIME st; GetLocalTime(&st); wchar_t ts[64]; _snwprintf(ts,64,L"%04d%02d%02d-%02d%02d%02d",st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond);
 std::wstring dir=g_mods_dir+L"\\snapshots"; ensure_dir(dir); dir+=L"\\"; dir+=ts; ensure_dir(dir);
 const wchar_t* pats[]={L"\\*.ini",L"\\*.sql",L"\\*.txt"};
 for(auto pat:pats){WIN32_FIND_DATAW fd;HANDLE h=FindFirstFileW((g_mods_dir+pat).c_str(),&fd);
  if(h!=INVALID_HANDLE_VALUE){do{CopyFileW((g_mods_dir+L"\\"+fd.cFileName).c_str(),(dir+L"\\"+fd.cFileName).c_str(),FALSE);}while(FindNextFileW(h,&fd));FindClose(h);}}
 plat_log("save snapshot written: %ls (mod config; game save path unconfirmed)\n",dir.c_str());
}
// Generic upgrade row. extra_cols/vals may be empty; id must be caller-stable.
extern "C" __declspec(dllexport) const char* FH4PlatformUpgradeOwnerCol(const char* table){
 static const std::map<std::string,const char*> owners={
  {"List_UpgradeAntiSwayFront","Ordinal"},{"List_UpgradeAntiSwayRear","Ordinal"},
  {"List_UpgradeBrakes","Ordinal"},{"List_UpgradeCarBody","Ordinal"},
  {"List_UpgradeCarBodyChassisStiffness","CarbodyId"},
  {"List_UpgradeCarBodyFrontBumper","CarBodyID"},{"List_UpgradeCarBodyHood","CarBodyID"},
  {"List_UpgradeCarBodyRearBumper","CarBodyID"},{"List_UpgradeCarBodySideSkirt","CarBodyID"},
  {"List_UpgradeCarBodyTireWidthFront","CarBodyId"},{"List_UpgradeCarBodyTireWidthRear","CarBodyId"},
  {"List_UpgradeCarBodyTrackSpacingFront","CarBodyId"},{"List_UpgradeCarBodyTrackSpacingRear","CarBodyId"},
  {"List_UpgradeCarBodyWeight","CarBodyId"},{"List_UpgradeDrivetrain","Ordinal"},
  {"List_UpgradeDrivetrainClutch","DrivetrainID"},{"List_UpgradeDrivetrainDifferential","DrivetrainID"},
  {"List_UpgradeDrivetrainDriveline","DrivetrainId"},{"List_UpgradeDrivetrainTransmission","DrivetrainID"},
  {"List_UpgradeEngine","Ordinal"},{"List_UpgradeEngineCSC","EngineID"},
  {"List_UpgradeEngineCamshaft","EngineID"},{"List_UpgradeEngineDSC","EngineID"},
  {"List_UpgradeEngineDisplacement","EngineID"},{"List_UpgradeEngineExhaust","EngineID"},
  {"List_UpgradeEngineFlywheel","EngineID"},{"List_UpgradeEngineFuelSystem","EngineID"},
  {"List_UpgradeEngineIgnition","EngineID"},{"List_UpgradeEngineIntake","EngineID"},
  {"List_UpgradeEngineIntercooler","EngineID"},{"List_UpgradeEngineManifold","EngineID"},
  {"List_UpgradeEngineOilCooling","EngineID"},{"List_UpgradeEnginePistonsCompression","EngineID"},
  {"List_UpgradeEngineRestrictorPlate","EngineID"},{"List_UpgradeEngineTurboQuad","EngineID"},
  {"List_UpgradeEngineTurboSingle","EngineID"},{"List_UpgradeEngineTurboTwin","EngineID"},
  {"List_UpgradeEngineValves","EngineID"},{"List_UpgradeMotor","Ordinal"},
  {"List_UpgradeMotorParts","MotorID"},{"List_UpgradeRearWing","Ordinal"},
  {"List_UpgradeRimSizeFront","Ordinal"},{"List_UpgradeRimSizeRear","Ordinal"},
  {"List_UpgradeSpringDamper","Ordinal"},{"List_UpgradeTireCompound","Ordinal"}};
 auto it=owners.find(table?table:"");
 return it==owners.end()?"":it->second;
}
static std::string sql_escape(const char* t){
 std::string o; for(const char* p=t?t:"";*p;p++){ if(*p=='\'')o+="''"; else o+=*p; } return o; }
extern "C" __declspec(dllexport) void FH4PlatformAddUpgradeDisplay(int type_id,int level,
    const char* name,const char* description,int sort_order){
 char sql[2048];
 _snprintf(sql,sizeof(sql),
  "INSERT OR REPLACE INTO Upgrades (id,TypeId,IsException,Name,Level,SortOrder,Description,IconPath,ImagePath) "
  "VALUES (%d,%d,0,'%s',%d,%d,'%s','','')",
  900000+type_id*100+level,type_id,sql_escape(name).c_str(),level,sort_order,
  sql_escape(description).c_str());
 plat_log("add upgrade display type=%d level=%d name=%s\n",type_id,level,name?name:"");
 FH4PlatformAddSql(sql);
}
extern "C" __declspec(dllexport) void FH4PlatformAddUpgrade(const char* table,const char* owner_col,long long id,long long owner,int level,int price,const char* extra_cols,const char* extra_vals){
 if(!table||strncmp(table,"List_Upgrade",12)!=0||!FH4PlatformUpgradeOwnerCol(table)[0]){
   plat_log("add upgrade REJECTED unknown table: %s\n",table?table:"(null)"); return; }
 if(!owner_col||!owner_col[0])owner_col=FH4PlatformUpgradeOwnerCol(table);
 // 5.1.8: vanilla List_Upgrade Ids max at 16,620,016; huge PartIds
 // fit/buy in-session but are lost on save/load (spacer audit).
 // Warn loudly, still queue (caller may know better).
 if(id>20000000) plat_log("add upgrade WARNING id=%lld > 20000000: vanilla max is 16620016, huge PartIds are lost on save/load (5.1.8 spacer audit), use a small dense ID\n",id);
 plat_log("add upgrade %s owner_col=%s id=%lld owner=%lld level=%d price=%d\n",
   table,owner_col,id,owner,level,price);
 char sql[2048];
 if(extra_cols&&extra_cols[0]) _snprintf(sql,sizeof(sql),"INSERT OR REPLACE INTO %s (Id,%s,Level,IsStock,Price,%s) VALUES (%lld,%lld,%d,0,%d,%s)",table,owner_col,extra_cols,id,owner,level,price,extra_vals);
 else _snprintf(sql,sizeof(sql),"INSERT OR REPLACE INTO %s (Id,%s,Level,IsStock,Price) VALUES (%lld,%lld,%d,0,%d)",table,owner_col,id,owner,level,price);
 FH4PlatformAddSql(sql);
}

// ---- 5.0.0 API surface (proven mechanisms only, docs/api.md) ----
static std::string g_mods_dir_a;
extern "C" __declspec(dllexport) const char* FH4PlatformVersion(){ return "5.2.12"; }
extern "C" __declspec(dllexport) int FH4PlatformApiVersion(){ return 2; }
extern "C" __declspec(dllexport) const char* FH4PlatformModsDir(){
 if(g_mods_dir_a.empty()){
   char buf[MAX_PATH];
   WideCharToMultiByte(CP_UTF8,0,g_mods_dir.c_str(),-1,buf,MAX_PATH,nullptr,nullptr);
   g_mods_dir_a=buf; }
 return g_mods_dir_a.c_str(); }
extern "C" __declspec(dllexport) int FH4PlatformIniInt(const char* file,const char* section,const char* key,int def){
 std::wstring ini=g_mods_dir+L"\\"+std::wstring(file,file+strlen(file));
 std::wstring sec(section,section+strlen(section)), k(key,key+strlen(key));
 return GetPrivateProfileIntW(sec.c_str(),k.c_str(),def,ini.c_str()); }
extern "C" __declspec(dllexport) void FH4PlatformIniSetInt(const char* file,const char* section,const char* key,int v){
 std::wstring ini=g_mods_dir+L"\\"+std::wstring(file,file+strlen(file));
 std::wstring sec(section,section+strlen(section)), k(key,key+strlen(key));
 wchar_t buf[32]; _snwprintf(buf,32,L"%d",v);
 WritePrivateProfileStringW(sec.c_str(),k.c_str(),buf,ini.c_str()); }
// 5.1.9 float ini helpers (FH3 parity): invariant '.' decimal,
// %.6g write, strtod read, missing/invalid returns default.
extern "C" __declspec(dllexport) double FH4PlatformIniFloat(const char* file,const char* section,const char* key,double def){
 std::wstring ini=g_mods_dir+L"\\"+std::wstring(file,file+strlen(file));
 std::wstring sec(section,section+strlen(section)), k(key,key+strlen(key));
 wchar_t buf[64];
 if(GetPrivateProfileStringW(sec.c_str(),k.c_str(),L"",buf,64,ini.c_str())==0)return def;
 wchar_t* e=nullptr; double v=_wcstod_l(buf,&e,_create_locale(LC_ALL,"C"));
 return (e==buf||*e||v!=v||v>1e308||v<-1e308)?def:v; }
extern "C" __declspec(dllexport) void FH4PlatformIniSetFloat(const char* file,const char* section,const char* key,double v){
 std::wstring ini=g_mods_dir+L"\\"+std::wstring(file,file+strlen(file));
 std::wstring sec(section,section+strlen(section)), k(key,key+strlen(key));
 wchar_t buf[64]; _snwprintf_l(buf,64,L"%.6g",_create_locale(LC_ALL,"C"),v);
 WritePrivateProfileStringW(sec.c_str(),k.c_str(),buf,ini.c_str()); }
// 5.1.9 controller button API (FH3 parity): XInput mask OR-ed
// across slots 0-3, foreground-gated. Button ids are the XINPUT
// wButtons bits (A=0x1000 B=0x2000 X=0x4000 Y=0x8000 LB=0x0100
// RB=0x0200 Back=0x0020 Start=0x0010 DPadUp=0x0001 Down=0x0002
// Left=0x0004 Right=0x0008 LThumb=0x0040 RThumb=0x0080).
// Pressed = edge since last Pressed query for that button.
extern "C" __declspec(dllexport) unsigned FH4PlatformPadButtons(){
 HWND fg=GetForegroundWindow(); DWORD pid=0;
 if(fg)GetWindowThreadProcessId(fg,&pid);
 if(pid!=GetCurrentProcessId())return 0;
 unsigned buttons=0;
 for(DWORD slot=0;slot<4;slot++){ XINPUT_STATE st{};
   if(XInputGetState(slot,&st)==ERROR_SUCCESS)buttons|=st.Gamepad.wButtons; }
 // 5.2.6: merge DualSense (platform-owned HID). XInput-only here made
 // Airride L3 invisible on a DualSense (no stick-held log at all).
 { struct PadSt{unsigned size,seq;int present,source;unsigned buttons;int lx,ly,rx,ry,l2,r2;unsigned long long tick;};
   PadSt ps{}; ps.size=sizeof(ps);
   if(FH4PlatformPadGetState(&ps)&&ps.present)buttons|=ps.buttons; }
 return buttons; }
extern "C" __declspec(dllexport) int FH4PlatformPadButtonDown(unsigned button){
 return (FH4PlatformPadButtons()&button)!=0; }
extern "C" __declspec(dllexport) int FH4PlatformPadButtonPressed(unsigned button){
 // Per-button edge state: two mods polling different buttons
 // must not steal each other's edges.
 static volatile LONG prev[16]={};
 unsigned now=FH4PlatformPadButtons();
 int pressed=0;
 for(int i=0;i<16;i++){ unsigned bit=1u<<i;
   unsigned was=(unsigned)InterlockedExchange(&prev[i],(now&bit)?1:0);
   if((button&bit)&&(now&bit)&&!was)pressed=1; }
 return pressed; }
extern "C" __declspec(dllexport) void* FH4PlatformHookVtableSlot(unsigned vtable_rva,int slot,void* fn){
 register_hook("vtable-slot",((unsigned long long)vtable_rva<<16)|(unsigned)slot,fn);
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 void** p=(void**)(base+vtable_rva)+slot;
 void* orig=*p; DWORD old=0;
 if(!VirtualProtect(p,8,PAGE_READWRITE,&old)){
   plat_log("hook vtable slot FAILED vt=0x%X slot=%d err=%lu\n",vtable_rva,slot,GetLastError());
   return nullptr; }
 *p=fn; VirtualProtect(p,8,old,&old);
 plat_log("hook vtable slot vt=0x%X slot=%d orig=%p fn=%p\n",vtable_rva,slot,orig,fn);
 return orig; }
extern "C" __declspec(dllexport) void FH4PlatformSwapDescriptor(unsigned rva,void* getter,void* setter,void** orig_getter,void** orig_setter){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 if(orig_getter)*orig_getter=*(void**)(base+rva+0x40);
 if(orig_setter)*orig_setter=*(void**)(base+rva+0x48);
 if(getter)*(void**)(base+rva+0x40)=getter;
 if(setter)*(void**)(base+rva+0x48)=setter; }
extern "C" __declspec(dllexport) void FH4PlatformRestoreDescriptor(unsigned rva,void* orig_getter,void* orig_setter){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 if(orig_getter)*(void**)(base+rva+0x40)=orig_getter;
 if(orig_setter)*(void**)(base+rva+0x48)=orig_setter; }
extern "C" __declspec(dllexport) void* FH4PlatformBoxInt(void* out,int v){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void* (*BoxFn)(void*,int*); ((BoxFn)(base+0x697AD0))(out,&v); return out; }
// Boxed bool singletons (dump: bool getters call 0x564280 true /
// 0x563F90 false, refcount at +8, net +1 into out), for bool-typed
// descriptor getters.
extern "C" __declspec(dllexport) void* FH4PlatformBoxBool(void* out,int v){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void* (*BoolFn)();
 void* obj=((BoolFn)(base+(v?0x564280:0x563F90)))();
 if(obj) InterlockedIncrement((LONG*)((char*)obj+8));
 if(out) *(void**)out=obj;
 return out; }
extern "C" __declspec(dllexport) void* FH4PlatformBoxFloat(void* out,float v){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void* (*BoxFn)(void*,float*); return ((BoxFn)(base+0x52DF20))(out,&v); }
extern "C" __declspec(dllexport) void FH4PlatformRaiseProperty(void* ds,unsigned rva){
 if(!ds)return;
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void (*RaiseFn)(void*,void*);
 ((RaiseFn)(base+0x1AB39A0))(ds,base+rva+0x20); }
// Command binding: delegate command returned directly in out with net +1
// refcount, cached per page, old delegates leaked. NEVER write the
// delegate into a page slot (4.2.6 slot-overwrite crash).
struct CmdBinding{ unsigned desc; void (*handler)(void*,void*); void* page; void* cmd; void* orig_getter; void* getter; volatile LONG installed; };
static std::vector<CmdBinding*> g_cmd_bindings;
static void* cmd_binding_getter(CmdBinding* b,void* out,void* obj){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 plat_log("cmd getter desc=0x%X obj=%p cached_page=%p cached_cmd=%p\n",b->desc,obj,b->page,b->cmd);
 if(obj&&b->page!=obj){
   struct PMF{void* fn;int adj;int pad;}; PMF pmf{(void*)b->handler,0,0};
   void* cmd=nullptr;
   typedef void* (*MakeDelegate)(void**,void*,PMF*);
   ((MakeDelegate)(base+0x1D48780))(&cmd,obj,&pmf);
   plat_log("delegate cmd desc=0x%X %p page %p (returned directly, page slot untouched)\n",b->desc,cmd,obj);
   if(cmd){ b->page=obj; b->cmd=cmd; } }
 if(out){ *(void**)out=b->cmd;
   if(b->cmd) InterlockedIncrement((LONG*)((char*)b->cmd+8)); }
 return out; }
template<int N> static void* cmd_getter_n(void* out,void*,void* obj){
 return cmd_binding_getter(g_cmd_bindings[N],out,obj); }
extern "C" __declspec(dllexport) void FH4PlatformBindCommand(unsigned desc,void (*handler)(void*,void*)){
 static void* getters[16]={(void*)cmd_getter_n<0>,(void*)cmd_getter_n<1>,(void*)cmd_getter_n<2>,(void*)cmd_getter_n<3>,
  (void*)cmd_getter_n<4>,(void*)cmd_getter_n<5>,(void*)cmd_getter_n<6>,(void*)cmd_getter_n<7>,
  (void*)cmd_getter_n<8>,(void*)cmd_getter_n<9>,(void*)cmd_getter_n<10>,(void*)cmd_getter_n<11>,
  (void*)cmd_getter_n<12>,(void*)cmd_getter_n<13>,(void*)cmd_getter_n<14>,(void*)cmd_getter_n<15>};
 if((int)g_cmd_bindings.size()>=16){ plat_log("bind command desc=0x%X rejected: 16-binding cap\n",desc); return; }
 CmdBinding* b=new CmdBinding{desc,handler,nullptr,nullptr,nullptr,nullptr,0};
 int idx=(int)g_cmd_bindings.size(); b->getter=getters[idx]; if(idx==0)g_cmd_bindings.reserve(16); g_cmd_bindings.push_back(b);
 // 5.0.1: descriptor may be uninitialized at DllMain (orig_getter=0 in
 // 5.0.0 log); game static init then overwrote our hijack -> EXTRAS.
 // Watchdog polls until vanilla getter appears, hijacks then, and
 // re-asserts if overwritten again. No game calls while waiting.
 static volatile LONG wd=0;
 if(InterlockedCompareExchange(&wd,1,0)==0){
   HANDLE t=CreateThread(nullptr,0,[](LPVOID)->DWORD{
     ULONGLONG t0=GetTickCount64();
     for(;;){
       unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
       for(size_t bi=0;bi<g_cmd_bindings.size();bi++){ auto* bb=g_cmd_bindings[bi];
         void** slot=(void**)(base+bb->desc+0x40);
         void* cur=*slot;
         if(cur&&cur!=bb->getter){
           bb->orig_getter=cur; *slot=bb->getter;
           InterlockedExchange(&bb->installed,1);
           plat_log("bind command desc=0x%X installed after %llums orig_getter=%p\n",
             bb->desc,(unsigned long long)(GetTickCount64()-t0),cur); } }
       Sleep(GetTickCount64()-t0<30000?5:250); }
     return 0; },nullptr,0,nullptr);
   if(t)CloseHandle(t); }
 plat_log("bind command desc=0x%X handler=%p queued (watchdog installs at descriptor init)\n",desc,(void*)handler); }
extern "C" __declspec(dllexport) void* FH4PlatformFindTransition(unsigned owner_type_rva,const char* name){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void* (*RegFn)(); void* reg=((RegFn)(base+0x177BED0))();
 if(!reg||IsBadReadPtr(reg,8)){ plat_log("find transition %s: registry bad\n",name); return nullptr; }
 void* type=base+owner_type_rva; void* head=*(void**)reg;
 if(!head||IsBadReadPtr(head,0x28)){ plat_log("find transition %s: head bad %p\n",name,head); return nullptr; }
 void* cur=*(void**)((char*)head+8); void* found=head; int steps=0;
 while(cur&&!IsBadReadPtr(cur,0x28)&&!*(unsigned char*)((char*)cur+0x19)&&steps++<10000){
   if(*(void**)((char*)cur+0x20)<type) cur=*(void**)((char*)cur+0x10);
   else { found=cur; cur=*(void**)cur; } }
 if(found==head||IsBadReadPtr(found,0x38)||type<*(void**)((char*)found+0x20)){
   plat_log("find transition %s: node NOT FOUND steps=%d\n",name,steps); return nullptr; }
 void** vec=*(void***)((char*)found+0x28); void** end=*(void***)((char*)found+0x30);
 if(!vec||!end||end<vec||end-vec>4096||IsBadReadPtr(vec,(size_t)((end-vec)*8))){
   plat_log("find transition %s: vector bad\n",name); return nullptr; }
 size_t want=strlen(name);
 for(void** it=vec;it<end;it++){ void* tr=*it;
   if(!tr||IsBadReadPtr(tr,0x38))continue;
   unsigned long long len=*(unsigned long long*)((char*)tr+0x20);
   unsigned long long cap=*(unsigned long long*)((char*)tr+0x28);
   const char* nm=cap>15?*(const char**)((char*)tr+0x10):(const char*)((char*)tr+0x10);
   if(len>128||!nm||IsBadReadPtr(nm,(size_t)len+1))continue;
   if(len==want&&!memcmp(nm,name,want)){
     plat_log("find transition %s: struct=%p id=%u\n",name,tr,*(unsigned*)((char*)tr+8));
     return tr; } }
 plat_log("find transition %s: NOT FOUND in vector count=%lld\n",name,(long long)(end-vec));
 return nullptr; }
extern "C" __declspec(dllexport) int FH4PlatformFireTransition(void* page,void* trans){
 if(!page||!trans){ plat_log("fire transition rejected page=%p trans=%p\n",page,trans); return 0; }
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 void* cmd=nullptr;
 typedef void* (*MakeTrans)(void*,void**,void*);
 ((MakeTrans)(base+0x1F7BB60))(page,&cmd,trans);
 plat_log("fire transition id=%u cmd=%p page=%p\n",*(unsigned*)((char*)trans+8),cmd,page);
 if(!cmd)return 0;
 void* iface=(char*)cmd+0x20; void** vt=*(void***)iface;
 typedef void (*ExecFn)(void*,void*); ((ExecFn)vt[1])(iface,nullptr);
 plat_log("fire transition executed id=%u\n",*(unsigned*)((char*)trans+8));
 return 1; }
extern "C" __declspec(dllexport) void* FH4PlatformMakeLiteral(const wchar_t* text){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void* (*AllocFn)(size_t); typedef void* (*CtorFn)(void*,const wchar_t*,int);
 void* o=((AllocFn)(base+0x27B2780))(0x18); if(!o)return nullptr;
 return ((CtorFn)(base+0x37D2320))(o,text,-1); }
extern "C" __declspec(dllexport) void* FH4PlatformMakeLoc(const char* table,unsigned hash){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void (*LocFn)(void**,const char*,unsigned);
 void* o=nullptr; ((LocFn)(base+0x37D3A50))(&o,table,hash); return o; }
extern "C" __declspec(dllexport) void FH4PlatformStringAddRef(void* o){
 if(o){ void** vt=*(void***)o; ((void(*)(void*))vt[0x10/8])(o); } }
extern "C" __declspec(dllexport) void FH4PlatformStringRelease(void* o){
 if(o){ void** vt=*(void***)o; ((void(*)(void*))vt[0x18/8])(o); } }
extern "C" __declspec(dllexport) void* FH4PlatformMakePopupItem(int id,const wchar_t* text){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 void* label=FH4PlatformMakeLiteral(text);
 void* item=((void*(*)(size_t,void*))(base+0x3B2B1F0))(0x58,((void*(*)())(base+0x1894C60))());
 plat_log("popup item id=%d label=%p item=%p\n",id,label,item);
 if(!item||!label)return nullptr;
 FH4PlatformStringAddRef(label); void* shared=label;
 ((void(*)(void*,int,void*,int))(base+0x1877460))(item,id,&shared,0);
 FH4PlatformStringRelease(label);
 plat_log("popup item done id=%d vt=%p\n",id,*(void**)item);
 return item; }
static void decref_obj(void* o){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 if(o&&--*(int*)((char*)o+8)==0)((void(*)(void*))(base+0x4B0570))(o); }
extern "C" __declspec(dllexport) void* FH4PlatformShowConfirmPopup(
    void* page,const wchar_t* title_text,const wchar_t* msg_text,
    int yes_id,int no_id,void* record){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void (*AppendFn)(void*,int,void*);
 AppendFn append=(AppendFn)(base+0x1755B90);
 void* title=FH4PlatformMakeLiteral(title_text);
 void* msg=FH4PlatformMakeLiteral(msg_text);
 plat_log("confirm step1 literal title=%p msg=%p\n",title,msg);
 void* list=nullptr;
 ((void*(*)(void**))(base+0x1699600))(&list);
 plat_log("confirm step2 list=%p vt=%p\n",list,list?*(void**)list:nullptr);
 if(!list){ FH4PlatformStringRelease(title); FH4PlatformStringRelease(msg); return nullptr; }
 void* yes=FH4PlatformMakePopupItem(yes_id,L"Yes");
 void* no=FH4PlatformMakePopupItem(no_id,L"No");
 if(!yes||!no){ FH4PlatformStringRelease(title); FH4PlatformStringRelease(msg); return nullptr; }
 int prop=*(int*)(*(char**)((char*)list+0x48)+0x28);
 plat_log("confirm step3 append YES prop=%d\n",prop);
 append(list,prop,yes); decref_obj(yes);
 prop=*(int*)(*(char**)((char*)list+0x48)+0x28);
 plat_log("confirm step4 append NO prop=%d\n",prop);
 append(list,prop,no); decref_obj(no);
 FH4PlatformStringAddRef(title); FH4PlatformStringAddRef(msg);
 typedef void* (*ShowFn)(void*,void*,void*,void*);
 void* confirm=((ShowFn)(base+0x1C79CF0))(page,&title,&msg,(char*)list+0x30);
 plat_log("confirm step5 popup=%p\n",confirm);
 FH4PlatformStringRelease(title); FH4PlatformStringRelease(msg);
 if(!confirm){ decref_obj(list); return nullptr; }
 ((void(*)(void*,int))(base+0x1DE2440))(confirm,6);
 plat_log("confirm step6 help buttons set\n");
 char* cl=(char*)calloc(1,0x40);
 *(void**)(cl+0x00)=base+0x5045C00;
 *(void**)(cl+0x08)=page;
 *(void**)(cl+0x10)=confirm;
 *(void**)(cl+0x18)=record;
 *(void**)(cl+0x38)=cl;
 plat_log("confirm step7 closure=%p manager=%p\n",(void*)cl,*(void**)(cl+0x38));
 ((void(*)(void*,int,void*,int))(base+0x1DE2350))(confirm,2,cl,1);
 plat_log("confirm step8 closure registered, Yes/No rows shown\n");
 decref_obj(list);
 return confirm; }
static void* career_obj(){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void* (*ObjFn)(); return ((ObjFn)(base+0x1C60730))(); }
extern "C" __declspec(dllexport) int FH4PlatformCreditsGet(){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 void* career=career_obj();
 if(!career||IsBadReadPtr(career,0x50))return -1;
 return ((int(*)(void*))(base+0x278D090))(career); }
extern "C" __declspec(dllexport) int FH4PlatformCreditsAdd(int amount,const char* reason){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 void* career=career_obj();
 plat_log("credits add step1 career=%p amount=%d reason=%s\n",career,amount,reason?reason:"");
 if(!career||IsBadReadPtr(career,0x50)){ plat_log("credits add abort: career null/bad\n"); return -1; }
 void* obj=*(void**)((char*)career+0x48);
 plat_log("credits add step2 obj=[career+0x48]=%p field60=%p\n",obj,
   obj&&!IsBadReadPtr(obj,0x78)?*(void**)((char*)obj+0x60):nullptr);
 if(!obj||IsBadReadPtr(obj,0x78)||!*(void**)((char*)obj+0x60)){
   plat_log("credits add abort: credits obj null/bad\n"); return -1; }
 int before=((int(*)(void*))(base+0x278D090))(career);
 // Reason struct {int,int,int,int; pad; std::string at +0x18}, ints
 // -1,-1,-1,0 from call sites; bare string at +0 crashes (4.4.9).
 char rs[0x38]={0}; *(int*)(rs+0)=-1; *(int*)(rs+4)=-1; *(int*)(rs+8)=-1;
 const char* r=reason?reason:"FH4ModPlatform"; size_t n=strlen(r); if(n>15)n=15;
 memcpy(rs+0x18,r,n); *(size_t*)(rs+0x28)=n; *(size_t*)(rs+0x30)=15;
 plat_log("credits add step3 before=%d target=%d reason=%s\n",before,before+amount,r);
 ((void(*)(void*,int,void*))(base+0x274A220))(obj,before+amount,rs);
 int after=((int(*)(void*))(base+0x278D090))(career);
 plat_log("credits %d -> %d\n",before,after);
 return after; }
extern "C" __declspec(dllexport) int FH4PlatformRecordInt(void* record,const char* name){
 if(!record)return 0; void** vt=*(void***)record;
 typedef int (*GetIntFn)(void*,const char*);
 return ((GetIntFn)vt[0xA0/8])(record,name); }
extern "C" __declspec(dllexport) void FH4PlatformWriteMediapc(const char* rel_path,const void* data,unsigned len){
 std::wstring rel(rel_path,rel_path+strlen(rel_path));
 std::wstring path=g_dir+L"\\mediapc\\"+rel;
 size_t slash=path.find_last_of(L'\\');
 if(slash!=std::wstring::npos){
   std::wstring dir=path.substr(0,slash);
   for(size_t i=3;i<dir.size();i++) if(dir[i]==L'\\') CreateDirectoryW(dir.substr(0,i).c_str(),nullptr);
   CreateDirectoryW(dir.c_str(),nullptr); }
 write_if_missing(path,(const unsigned char*)data,len);
 plat_log("mediapc write %s %u bytes\n",rel_path,len); }

// ---- Mods page service (was modscommand.dll, moved in 5.0.0) ----
// 4.9.1 EXTRAS UNAVAILABLE regression: command getter hijacks were
// installed by modscommand at mod-load time (~24s, gated loader), but
// the pause page caches command objects at creation. If the pause page
// was created before the hijack, the vanilla Extras command stayed
// cached and the Mods tile showed EXTRAS UNAVAILABLE; modscommand.log
// proved the getter was never called. Fix: platform installs the
// bindings from a DllMain-spawned thread, before pause page creation,
// and owns the page logic. modscommand.dll is now a thin stub.
static void mclg(const char* fmt,...){
 // 5.1.5: same critical-section pattern as plat_log (lock initialized
 // in DllMain before threads spawn); UI/poll/early-bind threads all
 // log here and previously interleaved/tore lines.
 bool locked=g_mclg_lock_ready!=0;
 if(locked)EnterCriticalSection(&g_mclg_lock);
 static FILE*f=nullptr; if(!f)f=_wfopen((g_mods_dir+L"\\modscommand.log").c_str(),L"a"); // 5.2.6 persistent
 if(f){ SYSTEMTIME st; GetLocalTime(&st);
  fprintf(f,"[%02d:%02d:%02d.%03d] ",st.wHour,st.wMinute,st.wSecond,st.wMilliseconds);
  va_list ap; va_start(ap,fmt); vfprintf(f,fmt,ap); va_end(ap); fflush(f); }
 if(locked)LeaveCriticalSection(&g_mclg_lock); }
static const unsigned kRowDesc[]={0x7F0DB70,0x7F0DBF0,0x7F0DC70,0x7F0DCF0,0x7F0DD70,0x7F0DDF0,
 0x7F0DE70,0x7F0DEF0,0x7F0DF70,0x7F0DFF0,0x7F0E070,0x7F0E0F0};
static const int kRowPool=12;
static const unsigned kVisDesc[]={0x7F0EB70,0x7F0EBF0,0x7F0EC70,0x7F0ECF0,0x7F0ED70,0x7F0EDF0,
 0x7F0EF70,0x7F0EFF0,0x7F0E170,0x7F0E1F0,0x7F0E270,0x7F0E2F0,0x7F0E370,0x7F0EA70};
static const int kVisPool=14;
struct SvcSetting{std::string section,key,label;int type=0;
 int min_v=0,max_v=100,step=1; std::string choices;};
struct SvcMod{std::string key,display,version; std::vector<SvcSetting> settings;};
static std::vector<SvcMod> g_svc_mods;
static void svc_load_manifest(){
 g_svc_mods.clear();
 FILE*f=_wfopen((g_mods_dir+L"\\mods-page.txt").c_str(),L"r");
 if(!f){mclg("mods-page.txt MISSING, no mods on page\n");return;}
 char line[512];
 while(fgets(line,sizeof(line),f)){ std::string t=line;
  while(!t.empty()&&(t.back()=='\n'||t.back()=='\r'))t.pop_back();
  std::vector<std::string> p; size_t at=0;
  while(true){size_t e=t.find('|',at);p.push_back(t.substr(at,e==std::string::npos?e:e-at));if(e==std::string::npos)break;at=e+1;}
  if(p.size()>=4&&p[0]=="mod")g_svc_mods.push_back({p[1],p[2],p[3],{}});
  else if(p.size()>=4&&p[0]=="setting"){int i=atoi(p[1].c_str());
   if(i>=0&&i<(int)g_svc_mods.size())g_svc_mods[i].settings.push_back(
     {p[2],p[3],p.size()>=6?p[5]:"",p.size()>=5?atoi(p[4].c_str()):0,
      p.size()>=7?atoi(p[6].c_str()):0,p.size()>=8?atoi(p[7].c_str()):100,
      p.size()>=9?atoi(p[8].c_str()):1,p.size()>=10?p[9]:""});} }
 fclose(f);
 mclg("manifest: %d mods\n",(int)g_svc_mods.size());
 for(size_t i=0;i<g_svc_mods.size();i++)mclg(" mod %d %s %s settings=%d\n",(int)i,g_svc_mods[i].key.c_str(),g_svc_mods[i].version.c_str(),(int)g_svc_mods[i].settings.size());
}
static volatile LONG g_view=-1;
// DualSense game-state v1. Fresh dynamics ticking is NOT driving
// (garage preview is simulated with frozen velocity 21-24 m/s and
// frozen position, log-proven 2027-01-01). Speed is position-delta
// ground speed; context discriminates by physical consistency.
// Scalar +0x1880 and velocity +0x120 are log-only comparators.
// Stationary-from-unknown stays context 0, not faked.
// 5.2.8 latch: once driving (ctx=1), stopping does NOT flip to
// garage -- the velocity vector freezes at its last value when
// stationary in the world too (24.38 m/s pinned, scalar1880=0,
// log 2027-01-01), so frozen velocity alone is not a garage
// signal. The inconsistent-frozen-velocity -> ctx=3 path applies
// only from unknown, i.e. never drove on this object.
// 5.2.10: the preview object (pos ~(0,-1130,0), simulated in the
// garage AND in the pause menu / alt-tab, log 2027-01-01) must
// never steal the player latch. Before, stale-latch promotion
// latched the preview obj, ctx became 3, and on return to the
// world the real player obj re-promoted with a fresh sampler
// (ctx=0), where stationary inconsistent velocity pinned ctx=3
// forever -- Airride lowering/auto-raise (speed valid only at
// ctx=1) never worked again until the car moved. Now a
// preview-position obj is rejected as a promotion candidate and
// only stamps g_preview_seen; GetGameState reports ctx=3 while
// that stamp is fresh (<1s) and the player is not moving, but
// the driving latch and last_moving survive underneath, so
// leaving pause/garage stationary reports ctx=1 again. The shop
// tick likewise no longer overrides a fresh latch, only fills
// in ctx=3 when there is no fresh latch at all. Re-promoting a
// previously latched obj restores its saved context/last_moving
// instead of a fresh sampler.
struct FH4GameState{ unsigned size,seq,valid_mask; int context;
 int garage_id; float rpm,speed_kmh,throttle,brake,clutch,steering;
 int gear; float wheel_slip[4]; int surface[4]; int collision;
 unsigned ui_event_seq; unsigned long long tick_ms; };
static FH4GameState g_gamestate{};
static void* g_dyn_obj=nullptr; static volatile ULONGLONG g_dyn_tick=0;
static void* g_dyn_orig437=nullptr; static volatile LONG g_dyn_hits=0;
static void* g_dyn_vt=nullptr;
static SRWLOCK g_dyn_lock=SRWLOCK_INIT;
struct DynSampler{
 void* cand=nullptr; int cand_hits=0;
 ULONGLONG last_sample=0,last_log=0,last_vel_change=0;
 float prev_vel[3]={}; bool have_vel=false;
 ULONGLONG vel_ring[128]={}; int vel_head=0;
 float anchor[3]={},anchor110[3]={}; ULONGLONG anchor_tick=0;
 bool anchor_valid=false,pos_valid=false;
 float pos_speed=0,pos110_speed=0,vel_mag=0,scalar1880=0;
 float pos[3]={},vel[3]={};
 int context=0; const char* reason="unknown";
 ULONGLONG drive_since=0,incons_since=0,last_moving=0;
};
static DynSampler g_dyn;
// 5.2.10 preview stamp + saved latches (see latch comment above).
// g_preview_seen is written lock-free from dyn_slot437/dyn_sample;
// g_dyn_saved is only touched under g_dyn_lock at promotion time.
static volatile ULONGLONG g_preview_seen=0;
static volatile LONG g_preview_active=0;
static volatile LONG g_gs_last_key=-1;
static volatile ULONGLONG g_gs_last_log=0;
struct DynLatchSave{ void* obj=nullptr; int context=0; ULONGLONG last_moving=0; };
static DynLatchSave g_dyn_saved[4]; static int g_dyn_saved_next=0;
static bool dyn_is_preview_pos(const float pos[3]){
 return fabsf(pos[0])<5.0f&&pos[1]<-1000.0f&&fabsf(pos[2])<5.0f; }
// Stamp preview presence; log the rejection verdict only on the
// transition into preview-present (gap >1s), never per call.
static void dyn_note_preview(void* obj,ULONGLONG now,const float pos[3]){
 ULONGLONG old=(ULONGLONG)InterlockedExchange64(
   (volatile LONG64*)&g_preview_seen,(LONG64)now);
 if(!old||now-old>1000){ InterlockedExchange(&g_preview_active,1);
  plat_log("telemetry: preview obj rejected obj=%p pos40=(%.1f,%.1f,%.1f) player latch kept obj=%p ctx=%d\n",
   obj,pos[0],pos[1],pos[2],g_dyn_obj,g_dyn.context); } }
static void dyn_save_latch_locked(){
 if(!g_dyn_obj)return;
 for(auto& s:g_dyn_saved) if(s.obj==g_dyn_obj){
   s.context=g_dyn.context; s.last_moving=g_dyn.last_moving; return; }
 DynLatchSave& s=g_dyn_saved[g_dyn_saved_next++&3];
 s.obj=g_dyn_obj; s.context=g_dyn.context; s.last_moving=g_dyn.last_moving; }
static float dyn_f(void* o,unsigned off){ return *(float*)((char*)o+off); }
static void dyn_log_locked(ULONGLONG now,bool force){
 if(!force&&now-g_dyn.last_log<2000)return;
 if(now-g_dyn.last_log<500)return;
 g_dyn.last_log=now;
 int ch=0; for(ULONGLONG t:g_dyn.vel_ring) if(t&&now-t<500)ch++;
 plat_log("telemetry: ctx=%d reason=%s obj=%p dyn_age=%llums vel=(%.2f,%.2f,%.2f) |vel|=%.2f scalar1880=%.2f pos40=(%.1f,%.1f,%.1f) pos_speed=%.2f pos110_speed=%.2f pos_valid=%d vel_changes_500=%d vel_change_age=%llums\n",
  g_dyn.context,g_dyn.reason,g_dyn_obj,(unsigned long long)(now-(ULONGLONG)g_dyn_tick),
  g_dyn.vel[0],g_dyn.vel[1],g_dyn.vel[2],g_dyn.vel_mag,g_dyn.scalar1880,
  g_dyn.pos[0],g_dyn.pos[1],g_dyn.pos[2],g_dyn.pos_speed,g_dyn.pos110_speed,
  g_dyn.pos_valid?1:0,ch,
  (unsigned long long)(g_dyn.last_vel_change?now-g_dyn.last_vel_change:999999));
}
static void dyn_sample(void* obj,ULONGLONG now){
 AcquireSRWLockExclusive(&g_dyn_lock);
 if(obj!=g_dyn_obj){ ReleaseSRWLockExclusive(&g_dyn_lock); return; }
 g_dyn.last_sample=now;
 float vel[3]={dyn_f(obj,0x120),dyn_f(obj,0x124),dyn_f(obj,0x128)};
 float pos[3]={dyn_f(obj,0x40),dyn_f(obj,0x44),dyn_f(obj,0x48)};
 float pos110[3]={dyn_f(obj,0x110),dyn_f(obj,0x114),dyn_f(obj,0x118)};
 bool finite=true;
 for(int i=0;i<3;i++) finite=finite&&std::isfinite(vel[i])&&std::isfinite(pos[i])&&std::isfinite(pos110[i]);
 if(!finite){ g_dyn.anchor_valid=false; g_dyn.pos_valid=false;
   ReleaseSRWLockExclusive(&g_dyn_lock); return; }
 memcpy(g_dyn.vel,vel,sizeof vel); memcpy(g_dyn.pos,pos,sizeof pos);
 g_dyn.vel_mag=sqrtf(vel[0]*vel[0]+vel[1]*vel[1]+vel[2]*vel[2]);
 g_dyn.scalar1880=dyn_f(obj,0x1880);
 // 5.2.10: latched obj itself at preview position (garage/pause
 // preview reusing it). Stamp preview presence for GetGameState
 // ctx=3, invalidate the pos-delta anchor for the teleport, but
 // keep context/last_moving/drive_since: the latch must survive
 // so returning to the world stationary is ctx=1 again. Return
 // before vel-ring/anchor updates so preview frozen velocity
 // does not pollute the sampler.
 if(dyn_is_preview_pos(pos)){
   g_dyn.anchor_valid=false; g_dyn.pos_valid=false; g_dyn.incons_since=0;
   dyn_note_preview(obj,now,pos);
   ReleaseSRWLockExclusive(&g_dyn_lock); return; }
 if(g_preview_active&&now-(ULONGLONG)g_preview_seen>1000){
   InterlockedExchange(&g_preview_active,0);
   plat_log("telemetry: preview gone, player latch kept obj=%p ctx=%d reason=%s last_moving_age=%llums\n",
    obj,g_dyn.context,g_dyn.reason,
    (unsigned long long)(g_dyn.last_moving?now-g_dyn.last_moving:999999)); }
 if(g_dyn.have_vel&&(fabsf(vel[0]-g_dyn.prev_vel[0])>1e-5f||
    fabsf(vel[1]-g_dyn.prev_vel[1])>1e-5f||fabsf(vel[2]-g_dyn.prev_vel[2])>1e-5f)){
   g_dyn.vel_ring[g_dyn.vel_head++&127]=now; g_dyn.last_vel_change=now; }
 memcpy(g_dyn.prev_vel,vel,sizeof vel); g_dyn.have_vel=true;
 if(!g_dyn.anchor_valid||now-g_dyn.anchor_tick>600){
   memcpy(g_dyn.anchor,pos,sizeof pos); memcpy(g_dyn.anchor110,pos110,sizeof pos110);
   g_dyn.anchor_tick=now; g_dyn.anchor_valid=true; g_dyn.pos_valid=false;
 } else if(now-g_dyn.anchor_tick>=100){
   float dt=(now-g_dyn.anchor_tick)/1000.0f;
   float dx=pos[0]-g_dyn.anchor[0],dy=pos[1]-g_dyn.anchor[1],dz=pos[2]-g_dyn.anchor[2];
   float raw=sqrtf(dx*dx+dy*dy+dz*dz)/dt;
   float ex=pos110[0]-g_dyn.anchor110[0],ey=pos110[1]-g_dyn.anchor110[1],ez=pos110[2]-g_dyn.anchor110[2];
   float raw110=sqrtf(ex*ex+ey*ey+ez*ez)/dt;
   if(raw>160.0f){ g_dyn.pos_valid=false; }
   else{
     if(raw<0.05f&&g_dyn.vel_mag<0.5f)raw=0;
     g_dyn.pos_speed=g_dyn.pos_valid?0.5f*g_dyn.pos_speed+0.5f*raw:raw;
     g_dyn.pos110_speed=raw110<160.0f?raw110:0;
     g_dyn.pos_valid=true;
   }
   memcpy(g_dyn.anchor,pos,sizeof pos); memcpy(g_dyn.anchor110,pos110,sizeof pos110);
   g_dyn.anchor_tick=now;
 }
 int ch=0; for(ULONGLONG t:g_dyn.vel_ring) if(t&&now-t<500)ch++;
 bool vel_live=g_dyn.last_vel_change&&now-g_dyn.last_vel_change<300&&ch>=8;
 bool moving=g_dyn.pos_valid&&g_dyn.pos_speed>0.5f&&
   fabsf(g_dyn.pos_speed-g_dyn.vel_mag)<=std::max(2.0f,0.35f*g_dyn.vel_mag);
 bool moving2=g_dyn.pos_valid&&vel_live&&g_dyn.pos_speed>0.25f;
 bool inconsistent=g_dyn.pos_valid&&g_dyn.vel_mag>2.0f&&
   g_dyn.pos_speed<0.25f&&!vel_live;
 // Preview position is handled above (stamp only, latch kept);
 // sampler context here is purely the player obj's own state.
 int old=g_dyn.context;
 if(moving||moving2){
   if(!g_dyn.drive_since)g_dyn.drive_since=now;
   g_dyn.incons_since=0; g_dyn.last_moving=now;
   if(now-g_dyn.drive_since>=100){g_dyn.context=1;g_dyn.reason="pos-delta-moving";}
 } else if(inconsistent&&g_dyn.context==1){
   // 5.2.8: stationary after driving. Frozen velocity is also
   // what a stopped world car shows; stay latched driving.
   // 5.2.10: preview/shop only mask this at GetGameState level
   // while actually present, they no longer clear the latch.
   g_dyn.drive_since=0; g_dyn.incons_since=0;
   g_dyn.reason="driving-latched-stationary-frozen-velocity";
 } else if(inconsistent){
   if(!g_dyn.incons_since)g_dyn.incons_since=now;
   g_dyn.drive_since=0;
   if(now-g_dyn.incons_since>=500){g_dyn.context=3;g_dyn.reason="inconsistent-frozen-velocity";}
 } else { g_dyn.drive_since=0; g_dyn.incons_since=0;
   if(g_dyn.context==1)g_dyn.reason="driving-latched-stationary-consistent"; }
 dyn_log_locked(now,g_dyn.context!=old);
 ReleaseSRWLockExclusive(&g_dyn_lock);
}
static unsigned char dyn_slot437(void* self){
  // No per-call log (5.2.6 lag). Installed AFTER mods load.
  if(self){ void* obj=(char*)self-0x560;
    if(*(void**)obj==g_dyn_vt){
      ULONGLONG now=GetTickCount64();
      InterlockedIncrement(&g_dyn_hits);
      if(obj==g_dyn_obj){ g_dyn_tick=now;
        if(now-g_dyn.last_sample>=10)dyn_sample(obj,now);
      } else {
        // 5.2.10: a preview-position obj (garage/pause-menu sim)
        // is never a promotion candidate, however stale the
        // player latch is, and never resets latch/context. It
        // only stamps preview presence for GetGameState ctx=3.
        // Checked on every non-latched call (3 float reads, no
        // log except the transition verdict in dyn_note_preview)
        // so preview_seen stays fresh even while the player obj
        // keeps ticking in the garage.
        float pos[3]={dyn_f(obj,0x40),dyn_f(obj,0x44),dyn_f(obj,0x48)};
        if(dyn_is_preview_pos(pos)){ dyn_note_preview(obj,now,pos); }
        else {
        // Player lock: promote only on dominant consecutive hits
        // or stale latch; AI/traffic interleaves, player dominates.
        AcquireSRWLockExclusive(&g_dyn_lock);
        if(obj==g_dyn.cand)g_dyn.cand_hits++; else{g_dyn.cand=obj;g_dyn.cand_hits=1;}
        bool stale=!g_dyn_obj||now-(ULONGLONG)g_dyn_tick>500;
        if(g_dyn.cand_hits>=16||stale){
          int hits=g_dyn.cand_hits; void* prev_obj=g_dyn_obj;
          dyn_save_latch_locked();
          // Same obj as a previously latched one (car switch
          // back, or displaced then stale again): restore its
          // context/last_moving, do not restart from ctx=0
          // where stationary frozen velocity would pin ctx=3.
          // Sampler mechanics (anchor/pos_valid/drive_since)
          // still start fresh; anchor_tick would be stale.
          bool restored=false; int restored_ctx=0; ULONGLONG restored_lm=0;
          for(auto& s:g_dyn_saved) if(s.obj==obj){
            restored=true; restored_ctx=s.context; restored_lm=s.last_moving; break; }
          g_dyn_obj=obj; g_dyn_tick=now;
          DynSampler fresh; g_dyn=fresh;
          if(restored){ g_dyn.context=restored_ctx; g_dyn.last_moving=restored_lm;
            g_dyn.reason=restored_ctx==1?"latch-restored-same-obj":
                         restored_ctx==3?"latch-restored-same-obj-garage":"unknown"; }
          plat_log("telemetry: player dyn obj=%p promoted hits=%d stale=%d prev_obj=%p restored=%d ctx=%d last_moving_age=%llums\n",
           obj,hits,stale?1:0,prev_obj,restored?1:0,g_dyn.context,
           (unsigned long long)(g_dyn.last_moving?now-g_dyn.last_moving:999999));
        }
        ReleaseSRWLockExclusive(&g_dyn_lock);
        }
      } } }
  typedef unsigned char(*Fn)(void*); return ((Fn)g_dyn_orig437)(self); }
static void install_telemetry_hook(){
  unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
  g_dyn_vt=(void*)(base+0x5B640E8);
  g_dyn_orig437=FH4PlatformHookVtableSlot(0x5B64190,437,(void*)dyn_slot437);
  plat_log("telemetry: dyn iface slot437 hook AFTER mods orig=%p (pos-delta speed, consistency context, no per-call log)\n",g_dyn_orig437); }
extern "C" __declspec(dllexport) int FH4PlatformGetGameState(FH4GameState* out){
 if(!out||out->size<sizeof(FH4GameState))return 0;
 unsigned sz=out->size; memset(out,0,sizeof(*out)); out->size=sz;
 out->seq=(unsigned)g_ui_event_seq;
 out->garage_id=g_upg_active_garage;
 ULONGLONG now=GetTickCount64(); out->tick_ms=now;
 out->valid_mask=0x1;
 out->rpm=-1; out->speed_kmh=-1; out->throttle=-1; out->brake=-1;
 out->clutch=-1; out->steering=0; out->gear=-999; out->collision=0;
 for(int i=0;i<4;i++){out->wheel_slip[i]=-1;out->surface[i]=-1;}
 AcquireSRWLockShared(&g_dyn_lock);
 int ctx=g_dyn.context; bool pos_valid=g_dyn.pos_valid;
 float pos_speed=g_dyn.pos_speed; void* o=g_dyn_obj;
 ULONGLONG last_moving=g_dyn.last_moving;
 ULONGLONG age=now-(ULONGLONG)g_dyn_tick;
 ReleaseSRWLockShared(&g_dyn_lock);
 ULONGLONG shop=(ULONGLONG)g_shop_tick;
 ULONGLONG preview=(ULONGLONG)g_preview_seen;
 bool preview_fresh=preview&&now-preview<1000;
 bool moving_recent=last_moving&&now-last_moving<1000;
 // 5.2.10 context resolution, semantics unchanged (0 unknown,
 // 1 driving, 2 menu, 3 garage/shop; speed only at ctx=1):
 // fresh preview presence masks the latch as ctx=3 while the
 // garage/pause preview is actually up and the player is not
 // moving in the world; the latch underneath is untouched, so
 // preview gone + latch ctx=1 reports ctx=1 even stationary.
 // The 30s shop tick no longer overrides a fresh latch (it
 // pinned a stationary world car to ctx=3 after pause/shop);
 // it only fills ctx=3 when no fresh latch exists and the
 // player obj is not ticking, newer than the last motion.
 int source=0; // 0 unknown 1 latch 2 view 3 preview 4 shop
 // 5.2.12: preview-fresh masking overcorrected. The preview
 // object ticks continuously while stationary in free roam too
 // (log 2027-01-01 18:11-18:12: gamestate flickered ctx=3
 // preview-fresh / ctx=1 latch at the same driveway position,
 // every L3 toggle landed in a ctx=3 window and was refused
 // context-not-driving, while lowering only succeeded in the
 // ctx=1 windows near the house -- read by the user as "only
 // lowers in the garage, not while driving"). Preview presence
 // alone is therefore NOT a garage signal. It masks only when
 // there is no fresh driving latch (pause/alt-tab: player dyn
 // goes stale; never drove: latch ctx!=1). A real upgrade shop
 // is told apart by the shop-query stamp (any enum, above):
 // shop stamp fresh, no motion since it, preview fresh -> ctx=3.
 // Driving away updates last_moving past the stamp and ctx=1
 // returns immediately; sitting in the shop without a query for
 // >5s falls back to the latch (logged, harmless visual only).
 bool shop_fresh=shop&&now-shop<5000&&shop>last_moving;
 if(g_view>=0){ out->context=2; source=2; }
 else if(shop_fresh&&preview_fresh&&!moving_recent){ out->context=3; source=4; }
 else if(preview_fresh&&!(ctx==1&&age<500)){ out->context=3; source=3; }
 else if(ctx!=0&&age<1500){ out->context=ctx; source=1; }
 else if(shop&&now-shop<30000&&shop>last_moving&&age>=1500){ out->context=3; source=4; }
 else out->context=0;
 // Verdict log on context/source transition only, rate-limited
 // to 1/s so preview flicker at the 1s edge cannot spam.
 int key=out->context*10+source;
 if(InterlockedExchange(&g_gs_last_key,key)!=key&&
    now-(ULONGLONG)g_gs_last_log>=1000){ g_gs_last_log=now;
  static const char* src_name[]={"unknown","latch","view","preview-fresh","shop-fallback"};
  plat_log("telemetry: gamestate ctx=%d source=%s latch_ctx=%d dyn_age=%llums preview_age=%llums shop_age=%llums last_moving_age=%llums\n",
   out->context,src_name[source],ctx,
   (unsigned long long)(age>999999?999999:age),
   (unsigned long long)(preview?now-preview:999999),
   (unsigned long long)(shop?now-shop:999999),
   (unsigned long long)(last_moving?now-last_moving:999999)); }
 if(o&&age<500&&*(void**)o==g_dyn_vt&&out->context==1){
   out->rpm=dyn_f(o,0x6AC)*9.549296f;
   out->throttle=dyn_f(o,0x1D70); out->brake=dyn_f(o,0x1D74);
   out->steering=dyn_f(o,0x1D78); out->clutch=dyn_f(o,0x1D7C);
   unsigned g=*(unsigned char*)((char*)o+0x100C);
   out->gear=(g==0?-1:(g==11?0:(int)g));
   for(int i=0;i<4;i++){ char* w=(char*)o+0x1DB0+i*0x15E0;
     out->surface[i]=*(unsigned char*)(w+0x1A1); }
   float dmg=dyn_f(o,0x6B4); if(dyn_f(o,0x57C)>dmg)dmg=dyn_f(o,0x57C);
   out->collision=(dmg>0.001f)?1:0;
   out->valid_mask|=0x2|0x8|0x10|0x20|0x40;
   if(pos_valid){ out->speed_kmh=pos_speed*3.6f; out->valid_mask|=0x4; }
 }
 out->ui_event_seq=(unsigned)g_ui_event_seq;
 g_gamestate=*out; static volatile LONG pub=0;
 if(InterlockedCompareExchange(&pub,1,0)==0)FH4PlatformPublishInterfaceEx("platform","dualsense.gamestate.v1",1,&g_gamestate);
 return 1; }
 static volatile LONG g_restart_dirty=0,g_restart_prompted=0; static volatile LONG g_sel=0;
static volatile LONG g_pending_a=0,g_pending_b=0;
// 5.1.8 focus restore: return selection saved on A-enter from
// Installed, restored on B-from-settings; pending focus request
// (group/prop) set by set_view, consumed by slot176 on page
// creation or immediately in set_view for in-page switches.
static volatile LONG g_return_sel=0;
static volatile LONG g_pending_focus=0,g_focus_group=0,g_focus_prop=0;
// 5.1.9: focus set is rejected while the target row is still
// Collapsed (DataTrigger visibility re-eval is queued after the
// raise; 5.1.8 log: submenu FindName elem=X but focus stayed on
// the Installed row, out2.b != elem, every A-enter). Pending
// focus therefore survives a failed attempt and retries on the
// UI thread (slot182 input) until it lands or the deadline
// passes. Success is out2.b == elem, never assumed.
static volatile ULONGLONG g_focus_deadline=0;
static volatile LONG g_focus_attempts=0;
// 5.1.7 exit watchdog: slot164 only queues "back"; if own page still
// receives input >1500ms later transition failed, recover in place.
static void* g_exit_page=nullptr; static volatile LONG g_exit_prev_view=0,g_exit_prev_sel=0;
static volatile ULONGLONG g_exit_tick=0;
static void disarm_exit_watchdog(const char* why){ if(g_exit_tick){mclg("exit watchdog disarmed (%s)\n",why);} g_exit_tick=0; g_exit_page=nullptr; }
static void clear_pending(const char* why){
 long a=InterlockedExchange(&g_pending_a,0), b=InterlockedExchange(&g_pending_b,0);
 if(a||b)mclg("pending Enter/Esc cleared (%s) a=%ld b=%ld\n",why,a,b); }
static void* g_ds=nullptr; static void* g_svc_page=nullptr;
// 5.1.5: capture the DataSource only from known descriptor indices
// (vis/row getters pass i>=0); an unknown descriptor's obj must not
// overwrite g_ds. Log when it changes to a different non-null pointer.
static void capture_ds(void* obj,const char* where){
 if(!obj)return;
 if(g_ds&&g_ds!=obj)mclg("g_ds changed %p -> %p (%s)\n",g_ds,obj,where);
 g_ds=obj; }
static volatile ULONGLONG g_arm_tick=0;
// View codes: 0 installed, 1..N per-mod settings, 101 All settings,
// 102 Updates, 103 About. Vis groups: same for 0..N, then N+1/N+2/N+3.
static int view_group(long v){ int n=(int)g_svc_mods.size();
 if(v>=0&&v<=n)return (int)v;
 if(v==101)return n+1; if(v==102)return n+2; if(v==103)return n+3; return -1; }
static int all_rows_count(){ int c=0;
 for(auto&m:g_svc_mods){ c+=1+(int)m.settings.size(); if(c>=12)return 12; } return c; }
static int view_rows(){ long v=g_view; if(v==0)return (int)g_svc_mods.size();
 if(v>0&&v<=(long)g_svc_mods.size())return 1+(int)g_svc_mods[v-1].settings.size();
 if(v==101)return all_rows_count();
 if(v==102)return 1+(int)std::min<size_t>(g_svc_mods.size(),11);
 if(v==103)return 4; return 0; }
static void raise_all(){
 if(!g_ds){mclg("raise_all: no DataSource captured yet\n");return;}
 // 5.0.2 audit: ItemsSource="{Binding OnOffOptions}" never evaluated on
 // the own page (empty On/Off); raise it before vis/row so items load
 // and SelectedIndex reapplies onto them.
 mclg("raise_all tid=%lu view=%ld\n",GetCurrentThreadId(),(long)g_view);
 mclg("raise OnOffOptions\n"); FH4PlatformRaiseProperty(g_ds,0x7F0EAF0);
 // New group Visible before old group Collapsed: never collapse the
 // focused row before its replacement exists (focus safety, 5.1.3).
 int cg=view_group(g_view);
 if(cg>=0&&cg<kVisPool){mclg("raise vis %d (current first)\n",cg);
   FH4PlatformRaiseProperty(g_ds,kVisDesc[cg]);}
 for(int i=0;i<kVisPool;i++){if(i==cg)continue;
   mclg("raise vis %d\n",i);FH4PlatformRaiseProperty(g_ds,kVisDesc[i]);}
 for(int i=0;i<kRowPool;i++){mclg("raise row %d\n",i);FH4PlatformRaiseProperty(g_ds,kRowDesc[i]);}
 mclg("raise_all done view=%ld ds=%p\n",(long)g_view,g_ds); }
// 5.1.8 focus a named row, exact vanilla slot148 recipe
// (0x1AF9430, dump-disassembled): name string ctor 0x3C25520,
// FindName 0x3BEA230(page,&name,&out), typecheck
// 0x3B41120(elem,0x3C15E80(0)), destroy 0x3C26DE0, then
// elem+0x80 subobject vt[3], focus set 0x3CD40D0(&out2,elem+0x80)
// with refcount release on out2.second. UI thread only: called
// from set_view (slot182/handler) and slot176, never poll.
static bool focus_row(void* page,int group,int prop,const char* why){
 char name[64];
 if(group==0&&prop==0)_snprintf(name,sizeof name,"FirstItem");
 else _snprintf(name,sizeof name,"ModsRow_%d_%d",group,prop);
 mclg("focus attempt %s group=%d prop=%d page=%p tid=%lu (%s)\n",
   name,group,prop,page,GetCurrentThreadId(),why);
 if(!page||IsBadReadPtr(page,0x1A0)||*(int*)((char*)page+0x198)!=1000){
   mclg("focus %s skipped: page not own Mods page (scene=%d)\n",name,
     page&&!IsBadReadPtr(page,0x1A0)?*(int*)((char*)page+0x198):-1);
   return false; }
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void* (*StrCtorFn)(void*,const char*,long long);
 typedef void (*StrDtorFn)(void*);
 typedef void* (*FindNameFn)(void*,void*,void*);
 typedef void* (*TypeFn)(int);
 typedef unsigned char (*TypeCheckFn)(void*,void*);
 char strbuf[64]={0}; void* out=nullptr;
 ((StrCtorFn)(base+0x3C25520))(strbuf,name,-1);
 void* elem=((FindNameFn)(base+0x3BEA230))(page,strbuf,&out);
 mclg("focus %s FindName elem=%p out=%p\n",name,elem,out);
 if(elem&&!IsBadReadPtr(elem,0x88)){
   void* type=((TypeFn)(base+0x3C15E80))(0);
   unsigned char ok=((TypeCheckFn)(base+0x3B41120))(elem,type);
   mclg("focus %s typecheck type=%p ok=%d\n",name,type,(int)ok);
   if(!ok)elem=nullptr;
 } else if(elem){ mclg("focus %s elem bad ptr, skipped\n",name); elem=nullptr; }
 ((StrDtorFn)(base+0x3C26DE0))(strbuf);
 if(!elem){ mclg("focus %s FAILED: element not found/typecheck, focus unchanged\n",name); return false; }
 void* sub=(char*)elem+0x80;
 void** vt=*(void***)sub;
 mclg("focus %s elem+0x80 vt=%p vt3=%p, calling vt[3] + focus set 0x3CD40D0\n",
   name,(void*)vt,vt?vt[3]:nullptr);
 if(!vt||IsBadReadPtr(vt,0x20)||!vt[3]){
   mclg("focus %s FAILED: bad subobject vtable\n",name); return false; }
 typedef void (*Vt3Fn)(void*); ((Vt3Fn)vt[3])(sub);
 struct{void* a; void* b;} out2={nullptr,nullptr};
 typedef void* (*FocusFn)(void*,void*);
 ((FocusFn)(base+0x3CD40D0))(&out2,sub);
 bool landed=(out2.b==elem);
 mclg("focus %s set done out2=%p/%p elem=%p landed=%d isvisible_bit22=%d viscache70=0x%X%s\n",name,out2.a,out2.b,elem,(int)landed,
   (int)((*(unsigned*)((char*)elem+0xC0)>>22)&1),*(unsigned*)((char*)elem+0x70),
   landed?"":" (focus did NOT move: target not yet Visible/focusable, will retry)");
 if(out2.b&&!IsBadReadPtr(out2.b,16)){
   if(--*(int*)((char*)out2.b+8)==0){
     typedef void (*ReleaseFn)(void*);
     ((ReleaseFn)(base+0x4B0570))(out2.b);
     mclg("focus %s refcount released to zero\n",name); } }
 return landed;
}
// 5.1.9 retry a pending focus request on the UI thread. Called
// from slot182 (any pressed action on the own page) before the
// action is handled, so the first navigation press after entering
// a submenu first lands focus on the Enabled row, then moves.
static void retry_pending_focus(void* page,const char* why){
 if(!g_pending_focus)return;
 if(!page||IsBadReadPtr(page,0x1A0)||*(int*)((char*)page+0x198)!=1000||g_view<0){
   InterlockedExchange(&g_pending_focus,0);
   mclg("focus retry dropped (%s): page/view no longer own Mods page view=%ld\n",why,(long)g_view);
   return; }
 long attempt=InterlockedIncrement(&g_focus_attempts);
 if(focus_row(page,(int)g_focus_group,(int)g_focus_prop,why)){
   InterlockedExchange(&g_pending_focus,0);
   mclg("focus retry landed attempt=%ld (%s) view=%ld sel=%ld\n",attempt,why,(long)g_view,(long)g_sel);
   return; }
 if(GetTickCount64()>g_focus_deadline){
   InterlockedExchange(&g_pending_focus,0);
   mclg("focus retry GAVE UP attempt=%ld (%s): deadline passed, focus still not on group=%ld prop=%ld view=%ld\n",
     attempt,why,(long)g_focus_group,(long)g_focus_prop,(long)g_view);
 } else mclg("focus retry attempt=%ld not landed yet (%s), pending kept\n",attempt,why);
}
static void set_view(long v,const char* why,ULONGLONG arm_ms=0,long sel=0){
 clear_pending("set_view");
 InterlockedExchange(&g_view,v);
 int rows=view_rows();
 if(sel<0)sel=0; if(rows>0&&sel>rows-1)sel=rows-1;
 InterlockedExchange(&g_sel,sel);
 g_arm_tick=GetTickCount64()+arm_ms;
 mclg("view -> %ld (%s) rows=%d sel=%ld\n",v,why,rows,sel);
 set_stage("modscommand","view-switch");
 if(v>=0){ raise_all();
   int group=view_group(v);
   InterlockedExchange(&g_focus_group,group);
   InterlockedExchange(&g_focus_prop,(LONG)sel);
   InterlockedExchange(&g_focus_attempts,0);
   g_focus_deadline=GetTickCount64()+3000;
   InterlockedExchange(&g_pending_focus,1);
   // In-page switch (slot182, UI thread): own page already
   // exists, focus now. Page-open switch (handler): g_svc_page
   // is not the own page yet, slot176 consumes the pending flag.
   if(g_svc_page&&!IsBadReadPtr(g_svc_page,0x1A0)&&
      *(int*)((char*)g_svc_page+0x198)==1000){
     // 5.1.9: immediate attempt usually fails on A-enter (row
     // still Collapsed); pending stays for slot182 retry.
     if(focus_row(g_svc_page,group,(int)sel,why))
       InterlockedExchange(&g_pending_focus,0);
     else mclg("focus pending kept after immediate attempt group=%d prop=%ld, slot182 will retry (%s)\n",
       group,sel,why); }
   else mclg("focus pending group=%d prop=%ld, slot176 will consume (%s)\n",
     group,sel,why);
 } }
// 5.1.8 default when the ini key is absent: slider = min,
// choice = 0 (first item), on/off = 1. Shipped slider/choice
// defaults are materialized in mods.ini by ensure_mods_ini.
static int setting_default(const SvcSetting& s){
 return s.type==1?s.min_v:s.type==2?0:1; }
static int row_value(int prop){
 long v=g_view;
 if(v==0) return 1; // enter-only rows, no value binding
 if(v>0&&v<=(long)g_svc_mods.size()){ const SvcMod& m=g_svc_mods[v-1];
  if(prop==0)return FH4PlatformIniInt("mods.ini","mods",m.key.c_str(),1);
  if(prop-1<(int)m.settings.size()){ const SvcSetting& s=m.settings[prop-1];
    return FH4PlatformIniInt("mods.ini",s.section.c_str(),s.key.c_str(),setting_default(s)); }
  return 1; }
 if(v==101){ int c=0;
  for(auto&m:g_svc_mods){ if(c==prop)return FH4PlatformIniInt("mods.ini","mods",m.key.c_str(),1); c++;
   for(auto&st:m.settings){ if(c==prop)return FH4PlatformIniInt("mods.ini",st.section.c_str(),st.key.c_str(),setting_default(st)); c++; } }
  return 1; }
 return 1; }
// 5.1.5: one enabled-write path for all three toggle sites
// (Installed / per-mod Enabled / All settings). Syncs [<mod>] Enabled
// when that key exists (sellcar), marks restart-dirty.
static void write_enabled(const std::string& mod,int val){
 FH4PlatformIniSetInt("mods.ini","mods",mod.c_str(),val);
 wchar_t buf[64];
 std::wstring ini=g_mods_dir+L"\\mods.ini";
 std::wstring sec(mod.begin(),mod.end());
 if(GetPrivateProfileStringW(sec.c_str(),L"Enabled",L"\x01absent",buf,64,ini.c_str())>0
    && wcscmp(buf,L"\x01absent")!=0){
   FH4PlatformIniSetInt("mods.ini",mod.c_str(),"Enabled",val);
   mclg("enabled sync [%s] Enabled=%d\n",mod.c_str(),val); }
 InterlockedExchange(&g_restart_dirty,1); }
// 5.1.5: current ini value if the key exists (sentinel distinguishes
// absent from present); absent keys are still materialized on write.
static bool ini_current_int(const std::string& section,const std::string& key,int* cur){
 wchar_t buf[64];
 std::wstring ini=g_mods_dir+L"\\mods.ini";
 std::wstring sec(section.begin(),section.end()), k(key.begin(),key.end());
 if(GetPrivateProfileStringW(sec.c_str(),k.c_str(),L"\x01absent",buf,64,ini.c_str())==0
    || wcscmp(buf,L"\x01absent")==0) return false;
 *cur=_wtoi(buf); return true; }
static void row_write(int prop,int val){
 long v=g_view;
 // Resolve the row to (section,key) first so clamp + unchanged-skip
 // apply uniformly. Bool rows (mod Enabled, type-0 settings) clamp
 // to 0/1; an unchanged value writes nothing, sets no dirty flag,
 // and fires no notify (5.1.5).
 std::string section,key,mod_key; bool is_enabled=false,is_bool=true,found=false;
 const SvcSetting* setting=nullptr; const char* what="";
 // 5.1.8: Installed rows are enter-only (no value binding);
 // Enabled lives at the top of each mod's settings submenu
 // (and in All settings). A stray write here is log-ignored.
 if(v==0){ mclg("row write ignored view0 prop=%d val=%d (enter-only Installed row)\n",prop,val);
   return; }
 else if(v>0&&v<=(long)g_svc_mods.size()){ const SvcMod& m=g_svc_mods[v-1];
  if(prop==0){ section="mods"; key=mod_key=m.key;
    is_enabled=found=true; what="enabled"; }
  else if(prop-1<(int)m.settings.size()){ setting=&m.settings[prop-1];
    section=setting->section; key=setting->key;
    is_bool=(setting->type==0); found=true; what="setting"; } }
 else if(v==101){ int c=0;
  for(auto&m:g_svc_mods){ if(c==prop){ section="mods";
      key=mod_key=m.key; is_enabled=found=true;
      what="all-settings toggle"; break; } c++;
   bool hit=false;
   for(auto&st:m.settings){ if(c==prop){ setting=&st;
       section=st.section; key=st.key; is_bool=(st.type==0);
       found=true; what="all-settings setting"; hit=true; break; } c++; }
   if(hit)break; } }
 if(!found){
  if(v==102||v==103)mclg("row write ignored in view %ld prop=%d val=%d (info rows)\n",v,prop,val);
  return; }
 if(setting&&setting->type==3){
   mclg("row write ignored %s/%s val=%d (enter-only link row)\n",
     section.c_str(),key.c_str(),val); return; }
 if(is_bool&&(val<0||val>1)){ mclg("row write clamp %s/%s %d -> %d (bool row)\n",
   section.c_str(),key.c_str(),val,val?1:0); val=val?1:0; }
 // 5.1.8 slider clamp to declared range; choice clamp to item
 // count. Slider writes can arrive in bursts while dragging, so
 // the write log below is rate-limited for slider rows.
 if(setting&&setting->type==1&&(val<setting->min_v||val>setting->max_v)){
   int clamped=val<setting->min_v?setting->min_v:setting->max_v;
   mclg("row write clamp %s/%s %d -> %d (slider %d..%d)\n",
     section.c_str(),key.c_str(),val,clamped,setting->min_v,setting->max_v);
   val=clamped; }
 if(setting&&setting->type==2){
   int n=0; if(!setting->choices.empty()){ n=1;
     for(char c:setting->choices)if(c==';')n++; }
   int hi=n>0?n-1:0;
   if(val<0||val>hi){ int clamped=val<0?0:hi;
     mclg("row write clamp %s/%s %d -> %d (choice 0..%d)\n",
       section.c_str(),key.c_str(),val,clamped,hi);
     val=clamped; } }
 int cur=0;
 if(ini_current_int(section,key,&cur)&&cur==val){
   mclg("row write unchanged %s/%s=%d, skipped (no ini write/dirty/notify)\n",
     section.c_str(),key.c_str(),val); return; }
 if(is_enabled){ write_enabled(mod_key,val);
   mclg("%s %s=%d (next start)\n",what,mod_key.c_str(),val); return; }
 FH4PlatformIniSetInt("mods.ini",section.c_str(),key.c_str(),val);
 if(setting&&setting->type==1){
   static volatile ULONGLONG last_slider_log=0; ULONGLONG now=GetTickCount64();
   if(now-last_slider_log>=1000){ last_slider_log=now;
     mclg("%s %s/%s=%d (slider, log rate-limited 1s)\n",what,section.c_str(),key.c_str(),val); } }
 else mclg("%s %s/%s=%d\n",what,section.c_str(),key.c_str(),val);
 notify_row_write(section,key,val); }
static int desc_index(const unsigned* pool,int n,void* desc){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 // 5.0.3: binding engine passes descriptor+0x20 subobject (same as
 // raise), not the base. 5.0.2 log proof: g_ds was captured (getter
 // ran) yet no first-call log and vis always returned 0, so every
 // row stayed Collapsed. Accept base and +0x20.
 for(int i=0;i<n;i++)if((unsigned char*)desc==base+pool[i]||
   (unsigned char*)desc==base+pool[i]+0x20)return i; return -1; }
static volatile LONG g_vis_logged[14]={};
static void* vis_getter(void* out,void* desc,void* obj){
 int i=desc_index(kVisDesc,kVisPool,desc); if(i>=0)capture_ds(obj,"vis getter");
 if(i<0){ static volatile LONG unk=0; if(InterlockedExchange(&unk,1)==0)
   mclg("vis getter UNKNOWN desc=%p base_rva=0x%llX obj=%p\n",desc,
     (unsigned long long)((unsigned char*)desc-(unsigned char*)GetModuleHandleW(nullptr)),obj); }
 int v=(i>=0&&view_group(g_view)==i)?1:0;
 if(i>=0&&InterlockedExchange(&g_vis_logged[i],1)==0)
   mclg("vis getter group %d first call view=%ld -> %d\n",i,(long)g_view,v);
 return FH4PlatformBoxInt(out,v); }
static void restore_rows(); static void install_rows();
static void exit_own_page(void* page,const char* why);
typedef void (*Slot182Fn)(void*,unsigned,int); static Slot182Fn g_orig182=nullptr;
typedef void (*InvokeFn)(void*); static InvokeFn g_orig_invoke=nullptr;
static void platform_invoke_hook(void* closure){
 void* popup=closure?*(void**)((char*)closure+0x10):nullptr;
 // 5.1.6: selected item comes from game fn 0x1E30330(popup), exactly
 // as vanilla invoke 0x1BC3EB0 and the proven Sell Car hook read it.
 // 5.1.5 read popup+0x2C8 directly: log proof id=-1 on Restart No,
 // then vanilla invoke dispatched id 9102 with record=nullptr into
 // handler 0x1BBB950, crash RVA 0x1BBB97F mov rax,[r8] r8=0.
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 typedef void* (*SelFn)(void*);
 void* item=popup?((SelFn)(base+0x1E30330))(popup):nullptr;
 int id=item&&!IsBadReadPtr(item,0x50)?*(int*)((char*)item+0x48):-1;
 if(g_restart_prompted)
   mclg("restart prompt invoke id=%d popup=%p item=%p\n",id,popup,item);
 if(id==9101){ mclg("restart prompt YES: relaunching game\n");
   wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr,exe,MAX_PATH);
   // 5.1.5: clear the Fitment+ once-per-process env marker before
   // relaunch, or the new process inherits it and skips the spacer /
   // ride-height SQL (fresh DB, no spacers). Pass the original
   // command line through instead of nullptr. Restored on failure
   // below so this still-running process keeps its F9 guard.
   SetEnvironmentVariableA("FH4_FITMENTPLUS_SQL_QUEUED",nullptr);
   mclg("restart: cleared FH4_FITMENTPLUS_SQL_QUEUED so relaunched game queues Fitment+ SQL\n");
   std::wstring cmdline=GetCommandLineW();
   mclg("restart: relaunching with original command line: %ls\n",cmdline.c_str());
   STARTUPINFOW si={sizeof(si)}; PROCESS_INFORMATION pi={};
   if(CreateProcessW(exe,cmdline.empty()?nullptr:&cmdline[0],nullptr,nullptr,FALSE,0,nullptr,g_dir.c_str(),&si,&pi)){
     CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
     mclg("restart: new process started, exiting current\n"); ExitProcess(0); }
   mclg("restart: CreateProcess FAILED err=%lu, staying; prompt cleared so B can retry\n",GetLastError());
   SetEnvironmentVariableA("FH4_FITMENTPLUS_SQL_QUEUED","1");
   mclg("restart: restored FH4_FITMENTPLUS_SQL_QUEUED=1 in current process (F9 guard intact)\n");
   InterlockedExchange(&g_restart_prompted,0);
   return; }
 if(id==9102){ mclg("restart prompt NO: restart later, exiting page\n");
   InterlockedExchange(&g_restart_dirty,0); InterlockedExchange(&g_restart_prompted,0);
   void* page=closure?*(void**)((char*)closure+0x08):nullptr;
   if(page)exit_own_page(page,"restart prompt NO");
   else mclg("restart prompt NO: closure page null, B exits normally\n");
   return; }
 // 5.1.5: any other invoke while the restart prompt is up is a
 // dismissal we do not own (B-out, other popup): clear prompted so
 // the page is not wedged forever, keep dirty so the next B
 // re-prompts. Vanilla invoke still runs below.
 if(g_restart_prompted){
   InterlockedExchange(&g_restart_prompted,0);
   mclg("restart prompt dismissed by invoke id=%d (not Yes/No): prompted cleared, dirty kept, next B re-prompts, vanilla invoke NOT forwarded (own page, record null)\n",id);
   return; }
 if(g_orig_invoke)g_orig_invoke(closure); }
static void exit_own_page(void* page,const char* why){
 // Vanilla B: slot182 0x1C5F810 -> slot164 0x1C5D820 directly.
 // No vt194/vt195 dirty gate in the B path (5.0.2 comment was wrong).
 // FH4PlatformFireTransition is PauseMenuTiled-only.
 if(!page||*(int*)((char*)page+0x198)!=1000){
   mclg("exit_own_page %s: page=%p scene=%d not own page, skipped\n",why,page,
     page?*(int*)((char*)page+0x198):-1); return; }
 if(g_view<0){ mclg("exit_own_page %s: already exiting, skipped\n",why); return; }
 clear_pending("exit_own_page");
 if(g_restart_dirty&&!g_restart_prompted){
   InterlockedExchange(&g_restart_prompted,1);
   mclg("exit with restart-needed changes: showing Restart now/later prompt (%s)\n",why);
   void* popup=FH4PlatformShowConfirmPopup(page,L"RESTART REQUIRED",
     L"Some changes apply on next start. Restart now?",9101,9102,nullptr);
   if(popup)return;
   InterlockedExchange(&g_restart_prompted,0);
   mclg("restart prompt FAILED to show (null), exiting page anyway (%s)\n",why); }
 g_exit_page=page; g_exit_prev_view=g_view; g_exit_prev_sel=g_sel; g_exit_tick=GetTickCount64();
 InterlockedExchange(&g_view,-1);
 // 5.1.7: keep g_ds for watchdog recovery; handler/slot176 clear it
 // on confirmed exit / next open.
 mclg("view -> -1 (B from installed, firing back, %s)\n",why); restore_rows();
 // 5.0.3: do NOT FireTransition the back struct. Transition-command
 // handler 0x1F7D170 reads page+0x498/+0x420 (beyond the 0x400 own
 // page alloc; [page+0x420]=0 -> crash 0x3AD06D0, 5.0.2 log).
 // Vanilla slot164 0x1C5D820 is the back path: ctx=page+0x280 ->
 // 0x3AD9570(page,&"back" at 0x7F0AFA8), else struct vt[2].
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 void* ctx=*(void**)((char*)page+0x280);
 auto qlen=[&](){ return ctx? (long long)(((char*)*(void**)((char*)ctx+0xC8)-
   (char*)*(void**)((char*)ctx+0xC0))/0x20) : -1; };
 mclg("firing back via vanilla slot164 page=%p ctx=%p ctx_e8=%u queue=%lld flag334=%u (%s)\n",page,
   ctx,ctx?*(unsigned char*)((char*)ctx+0xE8):0,qlen(),
   *(unsigned*)((char*)page+0x334),why);
 typedef unsigned char (*BackFn)(void*); unsigned char ok=((BackFn)(base+0x1C5D820))(page);
 mclg("back slot164 returned %d queue_after=%lld (%s)\n",ok,qlen(),why); }
static void slot182(void* page,unsigned action,int pressed){
 bool own=page&&*(int*)((char*)page+0x198)==1000;
 bool ab=(action==0xF4240||action==0xF423F);
 // 5.1.7: vanilla slot182 0x1C5F810 acts only on pressed==1.
 // Held-button repeats (pressed!=1, ~16ms) were treated as fresh
 // presses: one B hold cascaded settings->installed->exit (log
 // 18:17:04.912 view9->0, .939 exit with no pressed=1 line).
 if(own&&ab&&pressed!=1){
   if(pressed==0){ if(g_orig182)g_orig182(page,action,pressed); }
   else { static volatile ULONGLONG last_repeat_log=0; ULONGLONG now=GetTickCount64();
     if(now-last_repeat_log>=1000){ last_repeat_log=now;
       mclg("slot182 repeat action=0x%X pressed=%d consumed view=%ld sel=%ld\n",action,pressed,(long)g_view,(long)g_sel); } }
   return; }
 if(pressed==1) mclg("slot182 action=0x%X pressed=%d view=%ld sel=%ld tid=%lu page=%p scene=%d ctx=%p flag334=%u\n",
   action,pressed,(long)g_view,(long)g_sel,GetCurrentThreadId(),page,
   page?*(int*)((char*)page+0x198):-1,
   page?*(void**)((char*)page+0x280):nullptr,
   page?*(unsigned*)((char*)page+0x334):0);
 if(!own&&pressed==1&&g_exit_tick){ disarm_exit_watchdog("input on non-own page"); g_ds=nullptr; }
 if(own&&pressed==1&&g_exit_tick&&page==g_exit_page&&g_view<0){
   ULONGLONG elapsed=GetTickCount64()-g_exit_tick;
   if(elapsed<=1500){ if(ab){ mclg("slot182 action=0x%X swallowed, exit in flight elapsed=%llums\n",action,(unsigned long long)elapsed); return; } }
   else { long pv=g_exit_prev_view, ps=g_exit_prev_sel;
     mclg("exit watchdog RECOVER elapsed=%llums prev_view=%ld prev_sel=%ld flag334=%u ctx=%p: back transition did not take, restoring page, press again\n",
       (unsigned long long)elapsed,pv,ps,*(unsigned*)((char*)page+0x334),*(void**)((char*)page+0x280));
     disarm_exit_watchdog("recovered"); clear_pending("exit recovery");
     install_rows(); InterlockedExchange(&g_view,pv); InterlockedExchange(&g_sel,ps);
     g_arm_tick=GetTickCount64(); raise_all();
     InterlockedExchange(&g_focus_group,view_group(pv));
     InterlockedExchange(&g_focus_prop,(LONG)ps);
     InterlockedExchange(&g_focus_attempts,0);
     g_focus_deadline=GetTickCount64()+3000;
     InterlockedExchange(&g_pending_focus,1);
     if(focus_row(page,view_group(pv),(int)ps,"exit watchdog recovery"))
       InterlockedExchange(&g_pending_focus,0);
     return; } }
 if(own&&pressed==1&&g_restart_prompted&&g_restart_dirty&&ab){
   clear_pending("restart prompt open");
   mclg("slot182 action=0x%X ignored behind restart prompt (vanilla only)\n",action);
   if(g_orig182)g_orig182(page,action,pressed); return; }
 // 5.1.9: land pending submenu focus before handling this press
 // (visibility has applied by now); A/B view switches below set a
 // fresh pending request of their own.
 if(own&&pressed==1)retry_pending_focus(page,"slot182 retry");
 long pend_a=(own&&pressed==1&&action==0xF4240)?InterlockedExchange(&g_pending_a,0):0;
 long pend_b=(own&&pressed==1&&action==0xF423F)?InterlockedExchange(&g_pending_b,0):0;
 if(action==0xF4240&&pressed==1&&own&&g_view==0&&
    GetTickCount64()>=g_arm_tick&&g_sel>=0&&g_sel<(long)g_svc_mods.size()){
   mclg("A slot182 open settings mod %ld %s%s\n",(long)g_sel,g_svc_mods[g_sel].key.c_str(),pend_a?" (Enter queued)":"");
   InterlockedExchange(&g_return_sel,g_sel);
   mclg("return sel saved %ld for B-from-settings focus restore\n",(long)g_return_sel);
   set_view(g_sel+1,pend_a?"Enter queued":"A slot182"); return; }
 if(action==0xF4240&&pressed==1&&own&&g_view>0&&g_view<=(long)g_svc_mods.size()&&
    GetTickCount64()>=g_arm_tick&&g_sel>0){
   const SvcMod& m=g_svc_mods[g_view-1];
   if(g_sel-1<(long)m.settings.size()&&m.settings[g_sel-1].type==3){
     mclg("A slot182 link row %s/%s\n",m.key.c_str(),m.settings[g_sel-1].key.c_str());
     notify_row_write(m.settings[g_sel-1].section,m.settings[g_sel-1].key,1);
     return; } }
 if(action==0xF4240&&pressed==1&&own&&g_view==102&&g_sel==0&&
    GetTickCount64()>=g_arm_tick){
   mclg("A slot182 check for updates\n"); FH4PlatformCheckUpdates(); return; }
 if(action==0xF423F&&pressed==1&&own){
   if(g_view>0&&g_view<=(long)g_svc_mods.size()){
     set_view(0,pend_b?"Esc queued":"B from settings",0,g_return_sel); return; }
   exit_own_page(page,pend_b?"Esc queued":"slot182 B"); return; }
 if(own&&pressed==1&&action==0xF4240){
   mclg("A ignored in view %ld (consumed, no vanilla fallthrough)\n",(long)g_view);
   return; }
 if(g_orig182)g_orig182(page,action,pressed); }
typedef void (*Slot176Fn)(void*); static Slot176Fn g_orig176=nullptr;
static void slot176(void* page){
 if(g_exit_tick&&page!=g_exit_page){ disarm_exit_watchdog("different page created"); g_ds=nullptr; }
 g_svc_page=page;
 mclg("mods/hud page created page=%p view=%ld (view>=0 means OWN Mods page)\n",page,(long)g_view);
 if(g_orig176)g_orig176(page);
 mclg("page orig176 done ds=%p view=%ld\n",g_ds,(long)g_view);
 // 5.1.4: raise only when the created page IS the own Mods page
 // (scene 1000); a vanilla HUD page must not get our raises.
 if(g_view>=0&&page&&*(int*)((char*)page+0x198)==1000){ raise_all();
   // 5.1.8: consume pending focus request from set_view (page
   // open path; in-page switches focus immediately in set_view).
   if(g_pending_focus){
     if(focus_row(page,(int)g_focus_group,(int)g_focus_prop,"slot176 pending focus"))
       InterlockedExchange(&g_pending_focus,0);
     else mclg("slot176 focus not landed, pending kept for slot182 retry\n"); }
   else mclg("slot176 no pending focus request\n"); }
 else if(g_view>=0)mclg("slot176 raise skipped: scene=%d not own page\n",
   page?*(int*)((char*)page+0x198):-1); }
typedef void (*Slot177Fn)(void*); static Slot177Fn g_orig177=nullptr;
// 5.1.9: per-frame Update (vanilla deferred-focus precedent:
// slot177 override counts down ~5 frames then calls slot148).
// Retry pending focus here so submenu Enabled highlights with
// no user input; slot182 retry stays as fallback.
static void slot177(void* page){
 if(g_orig177)g_orig177(page);
 if(g_pending_focus&&g_view>=0&&page&&*(int*)((char*)page+0x198)==1000)
   retry_pending_focus(page,"slot177 retry"); }
static volatile LONG g_row_logged[12]={};
static void* row_getter(void* out,void* desc,void* obj){
 int i=desc_index(kRowDesc,kRowPool,desc); if(i>=0)capture_ds(obj,"row getter");
 if(i<0){ static volatile LONG unk=0; if(InterlockedExchange(&unk,1)==0)
   mclg("row getter UNKNOWN desc=%p base_rva=0x%llX obj=%p\n",desc,
     (unsigned long long)((unsigned char*)desc-(unsigned char*)GetModuleHandleW(nullptr)),obj); }
 int v=i>=0?row_value(i):1;
 if(i>=0&&InterlockedExchange(&g_row_logged[i],1)==0)
   mclg("row getter prop %d first call view=%ld -> %d ds=%p\n",i,(long)g_view,v,obj);
 return FH4PlatformBoxInt(out,v); }
static void row_setter(void* desc,void* obj,void* boxed){
 int i=desc_index(kRowDesc,kRowPool,desc);
 int v=boxed?*(int*)((char*)boxed+0x20):0;
 mclg("row setter prop=%d val=%d view=%ld\n",i,v,(long)g_view);
 if(i>=0&&g_view>=0)row_write(i,v); }
static volatile LONG g_rows_installed=0;
static void* g_orig_row_get[kRowPool]; static void* g_orig_row_set[kRowPool];
static void* g_orig_vis_get[kVisPool];
static void install_rows(){
 if(InterlockedCompareExchange(&g_rows_installed,1,0)!=0)return;
 set_stage("modscommand","install-rows-start");
 for(int i=0;i<kRowPool;i++)
   FH4PlatformSwapDescriptor(kRowDesc[i],(void*)row_getter,(void*)row_setter,
     &g_orig_row_get[i],&g_orig_row_set[i]);
 for(int i=0;i<kVisPool;i++)
   FH4PlatformSwapDescriptor(kVisDesc[i],(void*)vis_getter,nullptr,&g_orig_vis_get[i],nullptr);
 mclg("rows installed: %d row + %d vis descriptors (restored on close)\n",kRowPool,kVisPool); }
static void restore_rows(){
 if(InterlockedCompareExchange(&g_rows_installed,0,1)!=1)return;
 for(int i=0;i<kRowPool;i++)
   FH4PlatformRestoreDescriptor(kRowDesc[i],g_orig_row_get[i],g_orig_row_set[i]);
 for(int i=0;i<kVisPool;i++)
   FH4PlatformRestoreDescriptor(kVisDesc[i],g_orig_vis_get[i],nullptr);
 mclg("rows restored: HUD descriptors vanilla again\n"); }
static volatile LONG g_poll_started=0;
static DWORD WINAPI poll_thread(LPVOID){
 bool pa=true,pb=true,pu=false,pd=false,pe=true,ps=true;
 ULONGLONG stick_next=0;
 for(;;){
   Sleep(30);
   if(g_view<0){pa=pb=pu=pd=pe=ps=true;stick_next=0;continue;}
   // 5.1.5: foreground-pid gate like hotkey_thread. Alt-tabbed
   // Enter/Esc/arrows must not queue or move selection behind
   // another window; pending requests clear on focus loss and edge
   // states reset so a held key does not fire on refocus.
   { HWND fg=GetForegroundWindow(); DWORD pid=0;
     if(fg)GetWindowThreadProcessId(fg,&pid);
     if(pid!=GetCurrentProcessId()){
       clear_pending("poll focus lost");
       pa=pb=pu=pd=pe=ps=true; stick_next=0; continue; } }
   if(g_restart_prompted&&g_restart_dirty){ // prompt open: no queue/sel
     clear_pending("poll behind restart prompt");
     pa=pb=pu=pd=pe=ps=true; stick_next=0; continue; }
   // 5.1.5: poll all XInput slots 0-3, not just slot 0 (pad may
   // enumerate on any slot); buttons/stick OR across slots.
   WORD buttons=0; bool stick_up=false,stick_dn=false;
   for(DWORD slot=0;slot<4;slot++){ XINPUT_STATE st{};
     if(XInputGetState(slot,&st)!=ERROR_SUCCESS)continue;
     buttons|=st.Gamepad.wButtons;
     if(st.Gamepad.sThumbLY>16000)stick_up=true;
     else if(st.Gamepad.sThumbLY<-16000)stick_dn=true; }
   bool a=(buttons&XINPUT_GAMEPAD_A)!=0||(GetAsyncKeyState(VK_RETURN)&0x8000);
   bool b=(buttons&XINPUT_GAMEPAD_B)!=0||(GetAsyncKeyState(VK_ESCAPE)&0x8000);
   bool up=(buttons&XINPUT_GAMEPAD_DPAD_UP)!=0||(GetAsyncKeyState(VK_UP)&0x8000);
   bool dn=(buttons&XINPUT_GAMEPAD_DPAD_DOWN)!=0||(GetAsyncKeyState(VK_DOWN)&0x8000);
   // Analog stick selection sync (5.1.3): edge + 280ms repeat, ints only.
   if(GetTickCount64()>=stick_next){
     if(stick_up){up=true;stick_next=GetTickCount64()+280;}
     else if(stick_dn){dn=true;stick_next=GetTickCount64()+280;}
     else stick_next=0; }
   // 5.1.5: selection step guarded against a concurrent view change
   // (UI thread set_view resets sel=0): sample view before/after,
   // clamp sel into [0,rows-1], discard the step if view changed.
   { long v0=g_view; int rows=view_rows();
     if(g_view==v0&&rows>0){
       long sel=g_sel;
       if(sel<0||sel>rows-1){ sel=sel<0?0:rows-1;
         InterlockedExchange(&g_sel,sel);
         mclg("sel clamped to %ld (rows=%d view=%ld)\n",sel,rows,v0); }
       int delta=(dn&&!pd)?1:(up&&!pu)?-1:0;
       if(delta){ long ns=sel+delta;
         if(ns<0)ns=0; if(ns>rows-1)ns=rows-1;
         if(ns!=sel&&g_view==v0){ InterlockedExchange(&g_sel,ns);
           if(g_view!=v0){ InterlockedExchange(&g_sel,0);
             mclg("sel step discarded: view changed %ld -> %ld during step\n",
                  v0,(long)g_view); }
           else mclg("sel %ld view=%ld\n",ns,v0); } }
     } else if(g_view!=v0)
       mclg("sel step discarded: view changed %ld -> %ld\n",v0,(long)g_view); }
   // 5.1.3: poll NEVER switches views / raises / exits (TLS crash
   // 0x3CF2B66). Pad A/B arrive as slot182 actions 0xF4240/0xF423F on
   // the UI thread. Keyboard Enter/Esc only queue a request that
   // slot182 consumes on the UI thread; if the game maps them to the
   // same actions, the queue is ignored by the view checks there.
   bool enter=(GetAsyncKeyState(VK_RETURN)&0x8000)!=0;
   bool esc=(GetAsyncKeyState(VK_ESCAPE)&0x8000)!=0;
   if(enter&&!pe){InterlockedExchange(&g_pending_a,1);mclg("Enter queued (consumed in slot182)\n");}
   if(esc&&!ps){InterlockedExchange(&g_pending_b,1);mclg("Esc queued (consumed in slot182)\n");}
   pe=enter;ps=esc; (void)a;(void)b;
   pa=a;pb=b;pu=up;pd=dn; } }
static void handler_common(void* page,int which){
 set_stage("modscommand","handler-open");
 mclg("handler which=%d page=%p\n",which,page);
 // 5.1.5: gate on the startup-captured value, not the live ini:
 // toggling modscommand off on the page applies on next start and
 // must not lock the page out for the rest of this session.
 if(g_modscommand_enabled==0){
   mclg("modscommand disabled at startup capture, Mods page not opening\n"); return; }
 // 5.1.5: a previous page session that never exited cleanly must not
 // wedge this open. Reset prompted (dirty kept: next B re-prompts),
 // drop a stale DataSource, and let set_view below overwrite a stale
 // view. Normal open (view=-1, ds=nullptr, prompted=0) is untouched.
 if(g_restart_prompted){ InterlockedExchange(&g_restart_prompted,0);
   mclg("handler: stale restart-prompted flag reset (dirty kept)\n"); }
 if(g_view>=0){ mclg("handler: previous session never exited (stale view=%ld ds=%p), resetting ds; set_view overwrites view\n",
     (long)g_view,g_ds); g_ds=nullptr; }
 else if(g_ds){ mclg("handler: stale ds=%p with no active view, cleared\n",g_ds);
   g_ds=nullptr; }
 // 5.1.5: first-call getter logs are per page session, not per process.
 for(int i=0;i<kVisPool;i++)InterlockedExchange(&g_vis_logged[i],0);
 for(int i=0;i<kRowPool;i++)InterlockedExchange(&g_row_logged[i],0);
 svc_load_manifest(); install_rows();
 if(InterlockedCompareExchange(&g_poll_started,1,0)==0){
   HANDLE t=CreateThread(nullptr,0,poll_thread,nullptr,0,nullptr); if(t)CloseHandle(t);
   mclg("xinput poll started\n"); }
 long want=which==1?102:which==2?103:which==3?101:0;
 if(want>0&&view_group(want)>=kVisPool){
   mclg("handler view %ld over vis pool (%d mods), falling back to installed\n",want,(int)g_svc_mods.size());
   want=0; }
 disarm_exit_watchdog("handler open");
 set_view(want,"Mods tile/tab opened",600);
 mclg("handler: finding mods_page transition\n");
 void* trans=FH4PlatformFindTransition(0x7F1C2E0,"mods_page");
 mclg("handler page+0x280=%p trans=%p trans_id=%u\n",*(void**)((char*)page+0x280),trans,trans?*(unsigned*)((char*)trans+8):0);
 if(!trans){ mclg("mods_page transition missing, not firing\n"); return; }
 FH4PlatformFireTransition(page,trans); }
static void h_installed(void* p,void*){handler_common(p,0);}
static void h_updates(void* p,void*){handler_common(p,1);}
static void h_about(void* p,void*){handler_common(p,2);}
static void h_all(void* p,void*){handler_common(p,3);}

// 5.2.12 preview cursor detours (dump audit, see prev state above)
typedef void (*PrevFn)(void*,int); typedef void (*PageFn)(void*);
static PrevFn g_prev_orig197=nullptr; static PageFn g_prev_orig176=nullptr,g_prev_orig177=nullptr,g_prev_orig178=nullptr;
struct PrevStr{ char buf[16]; unsigned long long size,cap; };
static int prev_ds_int(void* ds,int row,const char* col){
 PrevStr st{}; size_t n=strlen(col); memcpy(st.buf,col,n+1); st.size=n; st.cap=15;
 void** vt=*(void***)ds; typedef int (*GetIntFn)(void*,int,PrevStr*,int);
 return ((GetIntFn)vt[21])(ds,row,&st,0); }
static void prev_slot197(void* page,int index){
 if(page&&!IsBadReadPtr(page,0x618)){
  int en=*(int*)((char*)page+0x5B8); int area=*(int*)((char*)page+0x590);
  void* coll=*(void**)((char*)page+0x3F0);
  void* ds=(coll&&!IsBadReadPtr(coll,0xC0))?*(void**)((char*)coll+0xB8):nullptr;
  int count=-1,partid=-1,level=-1,inb=-1,status=-1;
  if(ds&&!IsBadReadPtr(ds,0x160)){ void** vt=*(void***)ds;
   typedef int (*CountFn)(void*); count=((CountFn)vt[42])(ds);
   if(index>=0&&index<count){ partid=prev_ds_int(ds,index,"id");
    level=prev_ds_int(ds,index,"Level"); inb=prev_ds_int(ds,index,"InBasket");
    status=prev_ds_int(ds,index,"Status"); } }
  if(index<0||count<0||index>=count){ prev_clear("index-oob/no-dataset",page);
   plat_log("preview slot197 page=%p enum=%d area=%d index=%d/%d CLEAR (oob or no dataset)\n",page,en,area,index,count); }
  else { bool changed=!g_prev_active||g_prev_enum!=en||g_prev_partid!=partid||g_prev_page!=page;
   g_prev_page=page; g_prev_enum=en; g_prev_partid=partid; g_prev_level=level;
   InterlockedExchange(&g_prev_active,1); InterlockedIncrement64(&g_prev_serial);
   InterlockedIncrement(&g_ui_event_seq);
   InterlockedExchange64(&g_shop_tick,(LONG64)GetTickCount64());
   if(changed||en>=47)
    plat_log("preview slot197 page=%p enum=%d area=%d index=%d/%d partid=%d level=%d inbasket=%d status=%d serial=%lld\n",
     page,en,area,index,count,partid,level,inb,status,(long long)g_prev_serial);
   if(en>=47&&level>=0&&partid-(11000000+(en-47)*1000)!=level)
    plat_log("preview WARNING enum=%d partid=%d level=%d stage mismatch (partid trusted)\n",en,partid,level); } }
 if(g_prev_orig197)g_prev_orig197(page,index); }
static void prev_slot176(void* page){ plat_log("preview parts slot176 page=%p active=%ld enum=%ld\n",page,(long)g_prev_active,(long)g_prev_enum);
 if(g_prev_orig176)g_prev_orig176(page); }
static void prev_slot177(void* page){ if(g_prev_orig177)g_prev_orig177(page); }
static void prev_slot178(void* page){ plat_log("preview parts slot178 page=%p active=%ld enum=%ld (clearing)\n",page,(long)g_prev_active,(long)g_prev_enum);
 if(g_prev_page==page)prev_clear("parts-slot178",page);
 if(g_prev_orig178)g_prev_orig178(page); }
static void install_preview_hook(){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 void** vt=(void**)(base+0x5188D28);
 struct Want{int slot;unsigned rva;}; Want wants[]={{197,0x1FCBDC0},{176,0x1FC65F0},{177,0x1FCD2C0},{178,0x1FCCAB0}};
 for(auto&w:wants)if(vt[w.slot]!=(void*)(base+w.rva)){
  plat_log("preview hook REFUSED slot%d orig=%p expected base+0x%X (unknown build, PreviewStage stays -1)\n",w.slot,vt[w.slot],w.rva); return; }
 g_prev_orig197=(PrevFn)FH4PlatformHookVtableSlot(0x5188D28,197,(void*)prev_slot197);
 g_prev_orig176=(PageFn)FH4PlatformHookVtableSlot(0x5188D28,176,(void*)prev_slot176);
 g_prev_orig177=(PageFn)FH4PlatformHookVtableSlot(0x5188D28,177,(void*)prev_slot177);
 g_prev_orig178=(PageFn)FH4PlatformHookVtableSlot(0x5188D28,178,(void*)prev_slot178);
 plat_log("preview hook installed UpgradeCarParts vt=0x5188D28 slots197/176/177/178 orig197=%p\n",(void*)g_prev_orig197); }
// Early binding thread: command descriptors + HUD page hooks installed
// immediately, before the pause page can cache vanilla commands.
static DWORD WINAPI early_bind_thread(LPVOID){
 set_stage("platform","early-bind-start");
 { FILE*f=_wfopen((g_mods_dir+L"\\modscommand.log").c_str(),L"w");
   if(f){fprintf(f,"modscommand service 5.2.12 (platform-owned, early binding)\n");fclose(f);} }
 FH4PlatformBindCommand(0x7F22A70,h_installed); // Extras
 FH4PlatformBindCommand(0x7F20E70,h_updates);   // Achievements
 FH4PlatformBindCommand(0x7F20870,h_about);     // WhatsNew
 FH4PlatformBindCommand(0x7F206F0,h_all);       // PhotoMode
 g_orig176=(Slot176Fn)FH4PlatformHookVtableSlot(0x508C950,176,(void*)slot176);
 g_orig182=(Slot182Fn)FH4PlatformHookVtableSlot(0x508C950,182,(void*)slot182);
 g_orig177=(Slot177Fn)FH4PlatformHookVtableSlot(0x508C950,177,(void*)slot177);
 g_orig_invoke=(InvokeFn)FH4PlatformHookVtableSlot(0x5045C00,2,(void*)platform_invoke_hook);
 install_preview_hook();
 // telemetry slot437 deliberately NOT here: see install_telemetry_hook
 mclg("early binding installed: 4 command descriptors + HUD page slots 176/182 orig176=%p orig182=%p\n",
   (void*)g_orig176,(void*)g_orig182);
 set_stage("platform","early-bind-done idle");
 return 0; }
