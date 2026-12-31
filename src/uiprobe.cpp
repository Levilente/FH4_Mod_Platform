// UI probe: find pause-menu tile wiring anchors in FH4 image.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>
static std::wstring g_log;
static void lg(const char* fmt, ...) {
    FILE* f = _wfopen(g_log.c_str(), L"a"); if (!f) return;
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap); fclose(f);
}
#include <cstdarg>
static DWORD WINAPI run(LPVOID) {
    unsigned char* base = (unsigned char*)GetModuleHandleW(nullptr);
    DWORD pe = *(DWORD*)(base + 0x3C);
    DWORD size_image = *(DWORD*)(base + pe + 24 + 56);
    const char* needles[] = {
        "PART_Button_Hud", "PART_Button_Assists", "PART_Button_Controls", "PART_Button_Audio", "PART_Button_Video", "hud", "assists"
    };
    for (auto* nd : needles) {
        size_t len = strlen(nd);
        int found = 0;
        for (DWORD i = 0; i + len < size_image && found < 4; i++) {
            if (memcmp(base + i, nd, len) == 0 && base[i+len] == 0) {
                lg("string %s at RVA 0x%lX\n", nd, i);
                // lea xrefs: 48/4C 8D modrm disp32 targeting i
                int xrefs = 0;
                for (DWORD j = 0x1000; j + 7 < 0x4BB7200 && xrefs < 8; j++) {
                    if ((base[j] == 0x48 || base[j] == 0x4C) && base[j+1] == 0x8D &&
                        (base[j+2] & 0xC7) == 0x05) {
                        int32_t disp = *(int32_t*)(base + j + 3);
                        if (j + 7 + disp == (int64_t)i) {
                            lg("  lea xref at RVA 0x%lX\n", j); xrefs++;
                        }
                    }
                }
                if (!xrefs) lg("  no lea xrefs in .text\n");
                found++;
            }
        }
        if (!found) lg("string %s NOT FOUND\n", nd);
    }
    DWORD sites[]={0x1D81F4F,0x1D81EE2,0x1C6D416};
    for(DWORD st: sites){ lg("bytes around 0x%lX:",st); for(int k=-16;k<80;k++) lg(" %02X",base[st+k]); lg("\n"); }
    lg("uiprobe done\n");
    return 0;
}
extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir) {
    std::string d = mods_dir;
    g_log = std::wstring(d.begin(), d.end()) + L"\\uiprobe.log";
    FILE* f = _wfopen(g_log.c_str(), L"w");
    if (f) { fprintf(f, "uiprobe 0.1.0 init\n"); fclose(f); }
    HANDLE t = CreateThread(nullptr, 0, run, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
