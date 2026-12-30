// Hello mod: proves the platform loads fh4-mods DLLs and calls FH4ModInit.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <string>
extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir) {
    std::string p = std::string(mods_dir) + "\\hello.log";
    FILE* f = fopen(p.c_str(), "w");
    if (f) { fprintf(f, "hello mod loaded by FH4 Mod Platform, mods_dir=%s\n", mods_dir); fclose(f); }
}
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
