// hooktest 0.2.5: detour slot 9 (offset 0x48) of the 3 candidate
// objects found by 0.2.3, count calls and log the SQL-looking
// argument (3rd arg, FH6 CDatabase exec signature), forward
// everything, restore after 90s. Read-only: no SQL executed by us.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

static std::string g_log;
static CRITICAL_SECTION g_cs;
static void say(const char* fmt, ...) {
    char buf[1024]; va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    EnterCriticalSection(&g_cs);
    FILE* f = fopen(g_log.c_str(), "a");
    if (f) { fprintf(f, "%s\n", buf); fclose(f); }
    LeaveCriticalSection(&g_cs);
}

typedef uint64_t (*ExecFn)(void* self, void* out, void* sql, void* r9);

struct Candidate {
    uintptr_t global_rva;
    void** object_slot;      // address of global holding object ptr
    void* object;
    void** vtable;           // original vtable
    void** heap_vtable;      // our copy
    ExecFn original;
    volatile LONG calls;
    volatile LONG logged;
};

static Candidate g_cands[3];
static const uintptr_t kGlobals[3] = {0x7FE4E60, 0x80D8B10, 0x7F7C7C0};

static bool readable(const void* p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(p, &mbi, sizeof mbi)) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    uintptr_t start = (uintptr_t)p, end = start + n;
    uintptr_t region_end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
    return end <= region_end;
}

static void log_sql(int idx, void* sql) {
    if (!sql || !readable(sql, 64)) { say("cand%d sql ptr %p unreadable", idx, sql); return; }
    char buf[201]; int n = 0;
    const unsigned char* s = (const unsigned char*)sql;
    for (; n < 200; n++) {
        unsigned char c = s[n];
        if (c == 0) break;
        if (c < 0x20 || c > 0x7E) { buf[n] = '.'; }
        else buf[n] = (char)c;
    }
    buf[n] = 0;
    say("cand%d sql: %s", idx, buf);
}

template<int IDX>
static uint64_t detour(void* self, void* out, void* sql, void* r9) {
    Candidate& c = g_cands[IDX];
    LONG n = InterlockedIncrement(&c.calls);
    if (n <= 5) say("cand%d args self=%p out=%p sql=%p r9=%p", IDX, self, out, sql, r9); log_sql(IDX, sql); log_sql(IDX, out);
    return c.original(self, out, sql, r9);
}

static DWORD WINAPI worker(LPVOID) {
    say("hooktest 0.2.5 start, polling globals");
    for (int t = 0; t < 120; t++) {
        uintptr_t b = (uintptr_t)GetModuleHandleW(nullptr);
        int ready = 0;
        for (int i = 0; i < 3; i++) if (*(void**)(b + kGlobals[i])) ready++;
        if (ready == 3) break;
        Sleep(1000);
    }
    uintptr_t base = (uintptr_t)GetModuleHandleW(nullptr);
    ExecFn detours[3] = {detour<0>, detour<1>, detour<2>};
    for (int i = 0; i < 3; i++) {
        Candidate& c = g_cands[i];
        c.global_rva = kGlobals[i];
        c.object_slot = (void**)(base + kGlobals[i]);
        c.object = *c.object_slot;
        if (!c.object || !readable(c.object, 8)) {
            say("cand%d global RVA %llx object %p INVALID", i,
                (unsigned long long)kGlobals[i], c.object);
            continue;
        }
        c.vtable = *(void***)c.object;
        if (!readable(c.vtable, 64 * 8)) {
            say("cand%d vtable %p unreadable", i, (void*)c.vtable);
            continue;
        }
        c.original = (ExecFn)c.vtable[9];
        c.heap_vtable = (void**)VirtualAlloc(nullptr, 64 * 8,
                                             MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        memcpy(c.heap_vtable, c.vtable, 64 * 8);
        c.heap_vtable[9] = (void*)detours[i];
        InterlockedExchangePointer((void* volatile*)c.object, c.heap_vtable);
        say("cand%d hooked: object %p vtable RVA %llx slot9 RVA %llx", i, c.object,
            (unsigned long long)((uintptr_t)c.vtable - base),
            (unsigned long long)((uintptr_t)c.original - base));
    }
    Sleep(90000);
    for (int i = 0; i < 3; i++) {
        Candidate& c = g_cands[i];
        if (c.heap_vtable) {
            InterlockedCompareExchangePointer((void* volatile*)c.object,
                                              c.vtable, c.heap_vtable);
        }
        say("cand%d total calls=%ld", i, (long)c.calls);
    }
    say("hooktest 0.2.5 done, vtables restored");
    return 0;
}

extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir) {
    InitializeCriticalSection(&g_cs);
    g_log = std::string(mods_dir) + "\\hooktest.log";
    FILE* f = fopen(g_log.c_str(), "w");
    if (f) { fprintf(f, "hooktest 0.2.5 init\n"); fclose(f); }
    HANDLE t = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
