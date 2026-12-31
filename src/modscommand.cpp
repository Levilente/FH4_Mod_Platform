#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "fh4_platform_api.h"
// Thin stub since 5.0.0: Mods page logic is a platform service with
// early command binding (4.9.1 EXTRAS UNAVAILABLE was a late-binding
// race). This DLL only registers itself; mods.ini modscommand=0 still
// disables the page (platform checks it in the handler).
extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir){
 (void)mods_dir;
 FH4PlatformRegister("Mods Page","5.1.5");
 FH4PlatformLog("modscommand","stub 5.1.5: page logic in platform service");
}
extern "C" __declspec(dllexport) void FH4ModShutdown(){}
BOOL WINAPI DllMain(HINSTANCE,DWORD,LPVOID){return TRUE;}
