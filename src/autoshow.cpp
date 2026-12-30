// autoshow mod 0.1.0: first platform SQL.
// CDatabase identified by hooktest 0.2.5: global RVA 0x7F7C7C0,
// vtable RVA 0x5560640, exec slot 9 RVA 0x3387480,
// signature (self, out, sql, r9).
// On the first exec call through our detour (game thread), run
// UPDATE Data_Car SET NotAvailableInAutoshow=0 once, then forward.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

typedef uint64_t (*ExecFn)(void* self, void* out, void* sql, void* r9);
static ExecFn g_original = nullptr;
static void* g_object = nullptr;
static void** g_vtable = nullptr;
static void** g_heap_vtable = nullptr;
static volatile LONG g_done = 0;
static std::string g_log;

static void say(const char* msg) {
    FILE* f = fopen(g_log.c_str(), "a");
    if (f) { fprintf(f, "%s\n", msg); fclose(f); }
}

static uint64_t detour(void* self, void* out, void* sql, void* r9) {
    if (InterlockedCompareExchange(&g_done, 1, 0) == 0) {
        static char outbuf[65536];
        memset(outbuf, 0, sizeof outbuf);
        const char* stmt = "UPDATE Data_Car SET NotAvailableInAutoshow=0";
        uint64_t r = g_original(self, outbuf, (void*)stmt, nullptr);
        char buf[256];
        snprintf(buf, sizeof buf, "autoshow: ran [%s] ret=%llu", stmt,
                 (unsigned long long)r);
        say(buf);
    }
    return g_original(self, out, sql, r9);
}

static DWORD WINAPI worker(LPVOID) {
    uintptr_t base = (uintptr_t)GetModuleHandleW(nullptr);
    void** slot = (void**)(base + 0x7F7C7C0);
    for (int t = 0; t < 180 && !*slot; t++) Sleep(1000);
    g_object = *slot;
    if (!g_object) { say("autoshow: CDatabase global never appeared"); return 0; }
    g_vtable = *(void***)g_object;
    g_original = (ExecFn)g_vtable[9];
    g_heap_vtable = (void**)VirtualAlloc(nullptr, 64 * 8,
                                         MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    memcpy(g_heap_vtable, g_vtable, 64 * 8);
    g_heap_vtable[9] = (void*)detour;
    InterlockedExchangePointer((void* volatile*)g_object, g_heap_vtable);
    say("autoshow: hooked CDatabase exec, waiting for first call");
    return 0;
}

extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir) {
    g_log = std::string(mods_dir) + "\\autoshow.log";
    FILE* f = fopen(g_log.c_str(), "w");
    if (f) { fprintf(f, "autoshow mod init (0.1.0)\n"); fclose(f); }
    HANDLE t = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
