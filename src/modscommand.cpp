#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "fh4_platform_api.h"
// Thin stub since 5.0.0: Mods page logic is a platform service with
// early command binding (4.9.1 EXTRAS UNAVAILABLE was a late-binding
// race). This DLL only registers itself; mods.ini modscommand=0 still
// disables the page (platform checks it in the handler).
extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir){
 (void)mods_dir;
 FH4PlatformRegister("Mods Page","5.2.12");
 // 5.1.8: Power Unit choice row is back (choice rows render
 // now); declaration in mods.ini [rows], value persists in
 // [settings] modscommand_powerunits, read by PowerUnit API.
 FH4PlatformAddSettingRow("modscommand","powerunits","Power Unit",
   FH4_ROW_CHOICE,0,0,2,nullptr);
 FH4PlatformLog("modscommand","stub 5.2.12: page logic in platform service");
}
extern "C" __declspec(dllexport) void FH4ModShutdown(){}
BOOL WINAPI DllMain(HINSTANCE,DWORD,LPVOID){return TRUE;}
