#include "fh4_log.h"
#include "fh4_platform_api.h"
extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir){
 fh4log::init_start("hello",mods_dir);
 FH4PlatformRegister("Hello","1.0.0");
 fh4log::line("hello mod loaded by FH4 Mod Platform %s (API %d)\n",
   FH4PlatformVersion(),FH4PlatformApiVersion());
 fh4log::init_end();
}
extern "C" __declspec(dllexport) void FH4ModShutdown(){}
BOOL WINAPI DllMain(HINSTANCE,DWORD,LPVOID){return TRUE;}
