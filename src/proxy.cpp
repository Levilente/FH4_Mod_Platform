// FH4 Mod Platform platform 0.2.0 (0.1.2 preload fixed the legal-screen hang;
// which FH4 imports by ordinal: ordinal 4 = XInputGetCapabilities)
// xinput1_3.dll proxy: forwards every XInput call to the real system DLL,
// and on load writes fh4-mods\platform.log with the game exe's PE facts
// (timestamp, SizeOfImage, sections, imported DLL names). Read-only:
// no hooks, no patches, nothing in the game is touched.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static HMODULE g_real = nullptr;
static std::wstring g_dir; // folder holding this DLL (the game root)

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
__declspec(dllexport) DWORD WINAPI XInputGetState(DWORD i, void* s) {
    auto fn = (DWORD(WINAPI*)(DWORD, void*))real_proc("XInputGetState");
    DWORD r = fn ? fn(i, s) : ERROR_DEVICE_NOT_CONNECTED; return r;
}
__declspec(dllexport) DWORD WINAPI XInputSetState(DWORD i, void* v) {
    auto fn = (DWORD(WINAPI*)(DWORD, void*))real_proc("XInputSetState");
    return fn ? fn(i, v) : ERROR_DEVICE_NOT_CONNECTED;
}
__declspec(dllexport) DWORD WINAPI XInputGetCapabilities(DWORD i, DWORD f, void* c) {
    auto fn = (DWORD(WINAPI*)(DWORD, DWORD, void*))real_proc("XInputGetCapabilities");
    DWORD r = fn ? fn(i, f, c) : ERROR_DEVICE_NOT_CONNECTED; return r;
}
__declspec(dllexport) void WINAPI XInputEnable(BOOL e) {
    auto fn = (void(WINAPI*)(BOOL))real_proc("XInputEnable");
    if (fn) fn(e); 
}
__declspec(dllexport) DWORD WINAPI XInputGetDSoundAudioDeviceGuids(DWORD i, GUID* a, GUID* b) {
    auto fn = (DWORD(WINAPI*)(DWORD, GUID*, GUID*))real_proc("XInputGetDSoundAudioDeviceGuids");
    return fn ? fn(i, a, b) : ERROR_DEVICE_NOT_CONNECTED;
}
__declspec(dllexport) DWORD WINAPI XInputGetBatteryInformation(DWORD i, BYTE t, void* b) {
    auto fn = (DWORD(WINAPI*)(DWORD, BYTE, void*))real_proc("XInputGetBatteryInformation");
    return fn ? fn(i, t, b) : ERROR_DEVICE_NOT_CONNECTED;
}
__declspec(dllexport) DWORD WINAPI XInputGetKeystroke(DWORD i, DWORD f, void* k) {
    auto fn = (DWORD(WINAPI*)(DWORD, DWORD, void*))real_proc("XInputGetKeystroke");
    return fn ? fn(i, f, k) : ERROR_DEVICE_NOT_CONNECTED;
}
// Ordinal-only exports of the real xinput1_3.dll (guide button etc.).
__declspec(dllexport) DWORD WINAPI XInputGetStateEx(DWORD i, void* s) {
    auto fn = (DWORD(WINAPI*)(DWORD, void*))real_ord(100);
    return fn ? fn(i, s) : XInputGetState(i, s);
}
__declspec(dllexport) DWORD WINAPI XInputWaitForGuideButton(DWORD i, DWORD f, void* p) {
    auto fn = (DWORD(WINAPI*)(DWORD, DWORD, void*))real_ord(101);
    return fn ? fn(i, f, p) : ERROR_DEVICE_NOT_CONNECTED;
}
__declspec(dllexport) DWORD WINAPI XInputCancelGuideButtonWait(DWORD i) {
    auto fn = (DWORD(WINAPI*)(DWORD))real_ord(102);
    return fn ? fn(i) : ERROR_DEVICE_NOT_CONNECTED;
}
__declspec(dllexport) DWORD WINAPI XInputPowerOffController(DWORD i) {
    auto fn = (DWORD(WINAPI*)(DWORD))real_ord(103);
    return fn ? fn(i) : ERROR_DEVICE_NOT_CONNECTED;
}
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

static DWORD WINAPI focus_thread(LPVOID) {
    // Legal-screen freeze fix attempt: the game seems to wait for a
    // focus/activation event our presence disturbs; nudge foreground.
    for (int i = 0; i < 20; i++) {
        Sleep(500);
        HWND fg = GetForegroundWindow();
        DWORD pid = 0;
        if (fg) GetWindowThreadProcessId(fg, &pid);
        if (pid == GetCurrentProcessId()) return 0;
        struct Ctx { HWND best; } ctx{nullptr};
        EnumWindows([](HWND w, LPARAM p) -> BOOL {
            DWORD pid = 0; GetWindowThreadProcessId(w, &pid);
            if (pid == GetCurrentProcessId() && IsWindowVisible(w)) {
                ((Ctx*)p)->best = w; return FALSE;
            }
            return TRUE;
        }, (LPARAM)&ctx);
        if (ctx.best) {
            SetForegroundWindow(ctx.best);
            BringWindowToTop(ctx.best);
        }
    }
    return 0;
}

static DWORD WINAPI probe_thread(LPVOID) {
    Sleep(30000); // 0.3.1 diagnostic: delay all platform work
    std::wstring mods = g_dir + L"\\fh4-mods";
    CreateDirectoryW(mods.c_str(), nullptr);
    std::wstring logpath = mods + L"\\platform.log";
    FILE* log = _wfopen(logpath.c_str(), L"w");
    if (!log) return 0;
    fprintf(log, "FH4 Mod Platform 0.3.1 loaded as xinput1_3.dll\n");
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    fprintf(log, "process exe: %ls\n", exe);
    fprintf(log, "pid: %lu\n", GetCurrentProcessId());
    {
        wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH);
        std::wstring rp = std::wstring(sys) + L"\\xinput1_3.dll";
        g_real = LoadLibraryW(rp.c_str());
        fprintf(log, "real xinput: %ls -> %s (err %lu)\n", rp.c_str(),
                g_real ? "loaded" : "FAILED", GetLastError());
        if (g_real) {
            wchar_t mp[MAX_PATH]; GetModuleFileNameW(g_real, mp, MAX_PATH);
            fprintf(log, "real xinput module path: %ls\n", mp);
        }
    }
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
    fclose(log);
    // Load every mod DLL in fh4-mods (sorted by the filesystem), then
    // call its FH4ModInit(mods_dir) export if it has one.
    {
        std::wstring lp = mods + L"\\platform.log";
        FILE* l2 = _wfopen(lp.c_str(), L"a");
        WIN32_FIND_DATAW mfd;
        HANDLE mh = FindFirstFileW((mods + L"\\*.dll").c_str(), &mfd);
        if (mh != INVALID_HANDLE_VALUE) {
            do {
                std::wstring mp = mods + L"\\" + mfd.cFileName;
                HMODULE mod = LoadLibraryW(mp.c_str());
                if (l2) fprintf(l2, "mod load: %ls -> %s (err %lu)\n", mfd.cFileName,
                                mod ? "ok" : "FAILED", GetLastError());
                if (mod) {
                    auto init = (void (*)(const wchar_t*))GetProcAddress(mod, "FH4ModInit");
                    if (init) {
                        char dirbuf[MAX_PATH];
                        WideCharToMultiByte(CP_UTF8, 0, mods.c_str(), -1, dirbuf, MAX_PATH, nullptr, nullptr);
                        ((void (*)(const char*))init)(dirbuf);
                        if (l2) fprintf(l2, "mod init called: %ls\n", mfd.cFileName);
                    }
                }
            } while (FindNextFileW(mh, &mfd));
            FindClose(mh);
        }
        if (l2) { fprintf(l2, "platform ok: proxy + mod loader running\n"); fclose(l2); }
    }
    return 0;
    fprintf(log, "unreachable\n");
    fclose(log);
    return 0;
}

extern "C" __declspec(dllexport) BOOL WINAPI FH4ProbeDllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(inst, path, MAX_PATH);
        g_dir = path;
        size_t slash = g_dir.find_last_of(L'\\');
        if (slash != std::wstring::npos) g_dir.resize(slash);
        HANDLE t = CreateThread(nullptr, 0, probe_thread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);

    }
    return TRUE;
}
