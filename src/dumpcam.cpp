// Dump FH4's own decrypted CameraPhysics.xml / CameraSettings.ini from
// process memory (the zip entries are TFIT-encrypted on disk, but the
// game holds the plaintext while loading). Read-only memory scan.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

static std::string g_dir, g_log;
static void say(const char* fmt, ...) {
    char buf[1024]; va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    FILE* f = fopen(g_log.c_str(), "a");
    if (f) { fprintf(f, "%s\n", buf); fclose(f); }
}

static void dump_needle(const char* needle, const char* tag, size_t dump_len, int max_dumps) {
    size_t nl = strlen(needle);
    int found = 0;
    uint8_t* addr = nullptr;
    MEMORY_BASIC_INFORMATION mbi{};
    while (VirtualQuery(addr, &mbi, sizeof mbi)) {
        uint8_t* region = (uint8_t*)mbi.BaseAddress;
        size_t rsize = mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
            !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
            (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) {
            for (size_t i = 0; i + nl < rsize; ) {
                const uint8_t* hit = (const uint8_t*)memchr(region + i, needle[0], rsize - nl - i);
                if (!hit) break;
                i = hit - region;
                if (memcmp(region + i, needle, nl) == 0) {
                    found++;
                    if (found <= max_dumps) {
                        size_t avail = rsize - i;
                        size_t n = dump_len < avail ? dump_len : avail;
                        char path[MAX_PATH];
                        snprintf(path, sizeof path, "%s\\dump-%s-%d.bin", g_dir.c_str(), tag, found);
                        FILE* f = fopen(path, "wb");
                        if (f) { fwrite(region + i, 1, n, f); fclose(f); }
                        say("dumpcam: %s hit %d at %p region %zu bytes, dumped %zu", tag, found, region + i, rsize, n);
                    }
                    i += nl;
                } else i++;
            }
        }
        addr = region + rsize;
        if (addr < region) break;
    }
    say("dumpcam: %s total hits=%d", tag, found);
}

static DWORD WINAPI scan_thread(LPVOID) {
    say("dumpcam: waiting 10s for camera load");
    Sleep(10000);
    dump_needle("<CameraPhysics>", "physics", 600000, 6);
    dump_needle("FollowCam\\", "settings", 32768, 6);
    dump_needle("<FollowCam", "followcam", 600000, 4);
    say("dumpcam: done");
    return 0;
}

extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir) {
    g_dir = mods_dir;
    g_log = g_dir + "\\dumpcam.log";
    FILE* f = fopen(g_log.c_str(), "w");
    if (f) { fprintf(f, "dumpcam mod init (0.1.1, memchr scan)\n"); fclose(f); }
    HANDLE t = CreateThread(nullptr, 0, scan_thread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
