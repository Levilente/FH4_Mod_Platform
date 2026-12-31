#include "fh4_log.h"
#include "fh4_platform_api.h"
// Autoshow: every car available in the autoshow. One SQL statement via
// the platform add_sql service (was own CDatabase detour pre-5.0.0).
extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir){
 fh4log::init_start("autoshow",mods_dir);
 FH4PlatformRegister("Autoshow","1.0.0");
 FH4_STAGE("queue-autoshow-sql");
 FH4PlatformAddSql("UPDATE Data_Car SET NotAvailableInAutoshow=0");
 fh4log::line("autoshow: SQL queued via FH4PlatformAddSql\n");
 FH4_STAGE("autoshow-queued idle");
 fh4log::init_end();
}
extern "C" __declspec(dllexport) void FH4ModShutdown(){}
BOOL WINAPI DllMain(HINSTANCE,DWORD,LPVOID){return TRUE;}
