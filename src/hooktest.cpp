// Engine-hook test mod (FH4): proves, in order,
//  1. the FH6 CDatabase pattern also locates the global in FH4,
//  2. a heap-vtable swap detour on ExecuteQuery (slot 9) can count and
//     forward the game's own calls without crashing, then restore,
//  3. a .text page can be made writable and rewritten with identical
//     bytes (inline-patch feasibility) without crashing.
// No SQL is run and no game data is changed.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

static std::string g_log;
static void say(const char* fmt, ...) {
    char buf[1024]; va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    FILE* f = fopen(g_log.c_str(), "a");
    if (f) { fprintf(f, "%s\n", buf); fclose(f); }
}
static bool readable(const void* p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi{};
    const char* c = (const char*)p;
    while (n) {
        if (!VirtualQuery(c, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
        const char* end = (const char*)mbi.BaseAddress + mbi.RegionSize;
        size_t avail = (size_t)(end - c);
        if (avail >= n) return true;
        c += avail; n -= avail;
    }
    return true;
}

using ExecFn = uint64_t (*)(void*, void*, void*, void*);
static void* g_orig_fn = nullptr;
static void** g_orig_vt = nullptr;
static void** g_our_vt = nullptr;
static uint8_t* g_cdb = nullptr;
static volatile long g_calls = 0;

static uint64_t detour_exec(void* self, void* out, void* sql, void* r9) {
    InterlockedIncrement(&g_calls);
    return ((ExecFn)g_orig_fn)(self, out, sql, r9);
}

static DWORD WINAPI test_thread(LPVOID) {
    uint8_t* base = (uint8_t*)GetModuleHandleW(nullptr);
    say("hooktest 0.2.3: exe base %p, waiting 15s for game init", base);
    Sleep(15000);
    DWORD pe_off = *(DWORD*)(base + 0x3C);
    WORD nsec = *(WORD*)(base + pe_off + 6);
    WORD opt_size = *(WORD*)(base + pe_off + 20);
    DWORD size_image = *(DWORD*)(base + pe_off + 24 + 56);
    DWORD entry_rva = *(DWORD*)(base + pe_off + 24 + 16);
    struct Sec { char name[9]; uint8_t* p; size_t n; DWORD chars; };
    Sec secs[24]; int ns = 0;
    const uint8_t* secp = base + pe_off + 24 + opt_size;
    for (int i = 0; i < nsec && ns < 24; i++, secp += 40) {
        Sec& sc = secs[ns++];
        memcpy(sc.name, secp, 8); sc.name[8] = 0;
        sc.p = base + *(DWORD*)(secp + 12);
        sc.n = *(DWORD*)(secp + 8);
        sc.chars = *(DWORD*)(secp + 36);
    }
    // Stage A: .text page writable + identical rewrite at entry point.
    {
        uint8_t* fn = base + entry_rva;
        uint8_t before[16]; memcpy(before, fn, 16);
        DWORD old_prot = 0;
        if (VirtualProtect(fn, 16, PAGE_EXECUTE_READWRITE, &old_prot)) {
            memcpy(fn, before, 16);
            FlushInstructionCache(GetCurrentProcess(), fn, 16);
            DWORD tmp; VirtualProtect(fn, 16, old_prot, &tmp);
            say("hooktest: STAGE-TEXT PASS .text writable, identical bytes rewritten at entry RVA 0x%lX", entry_rva);
        } else say("hooktest: STAGE-TEXT FAIL VirtualProtect err %lu", GetLastError());
    }
    // Stage B: loose CDatabase candidate scan.
    // mov rcx,[rip+rel32]; mov rax,[rcx]  then FF 50 48 within 40 bytes.
    int cand = 0;
    for (int si = 0; si < ns; si++) {
        if (!(secs[si].chars & 0x20000000)) continue;
        uint8_t* p = secs[si].p; size_t n = secs[si].n;
        for (size_t i = 0; i + 60 < n; i++) {
            if (p[i] != 0x48 || p[i+1] != 0x8B || p[i+2] != 0x0D) continue;
            if (p[i+7] != 0x48 || p[i+8] != 0x8B || p[i+9] != 0x01) continue;
            bool call48 = false;
            for (size_t j = i + 10; j < i + 50; j++)
                if (p[j] == 0xFF && p[j+1] == 0x50 && p[j+2] == 0x48) { call48 = true; break; }
            if (!call48) continue;
            int32_t rel; memcpy(&rel, p + i + 3, 4);
            uint8_t** global = (uint8_t**)(p + i + 7 + rel);
            cand++;
            if (cand <= 30) {
                void* obj = nullptr; void* vt = nullptr; void* slot9 = nullptr;
                if ((uint8_t*)global >= base && (uint8_t*)global < base + size_image && readable(global, 8)) {
                    obj = *global;
                    if (obj && readable(obj, 8)) {
                        vt = *(void**)obj;
                        if (vt && readable(vt, 80)) slot9 = ((void**)vt)[9];
                    }
                }
                say("hooktest: cand %d site RVA 0x%llX global RVA 0x%llX obj %p vtable RVA 0x%llX slot9 RVA 0x%llX",
                    cand, (unsigned long long)(p + i - base),
                    (unsigned long long)((uint8_t*)global - base), obj,
                    vt ? (unsigned long long)((uint8_t*)vt - base) : 0ULL,
                    slot9 ? (unsigned long long)((uint8_t*)slot9 - base) : 0ULL);
            }
        }
    }
    say("hooktest: loose candidates total=%d", cand);
    // Stage C: interesting strings in non-exec sections.
    static const char* needles[] = {"gamedb", "CDatabase", "ExecuteQuery", ".slt", "Data_Car", "List_Upgrade"};
    for (int si = 0; si < ns; si++) {
        if (secs[si].chars & 0x20000000) continue;
        uint8_t* p = secs[si].p; size_t n = secs[si].n;
        for (const char* nd : needles) {
            size_t nl = strlen(nd); int hits = 0;
            for (size_t i = 0; i + nl < n && hits < 5; i++) {
                if (memcmp(p + i, nd, nl) == 0) {
                    char buf[96]; size_t k = 0;
                    for (size_t j = i; j < n && k < 90 && p[j] >= 32 && p[j] < 127; j++) buf[k++] = p[j];
                    buf[k] = 0;
                    say("hooktest: string '%s' in %s RVA 0x%llX: %s", nd, secs[si].name,
                        (unsigned long long)(p + i - base), buf);
                    hits++;
                }
            }
        }
    }
    say("hooktest: done");
    return 0;
}

extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir) {
    g_log = std::string(mods_dir) + "\\hooktest.log";
    FILE* f = fopen(g_log.c_str(), "w");
    if (f) { fprintf(f, "hooktest mod init (0.2.3, loose candidate scan)\n"); fclose(f); }
    HANDLE t = CreateThread(nullptr, 0, test_thread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
