// Read-only probes: LaunchControl / AntiLag / DualSense offsets. No writes.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include "fh4_log.h"
#include "fh4_platform_api.h"
#include <cstdarg>
static std::wstring g_log; static unsigned char* g_base;
static void lg(const char*fmt,...){FILE*f=_wfopen(g_log.c_str(),L"a");if(!f)return;va_list a;va_start(a,fmt);vfprintf(f,fmt,a);va_end(a);fclose(f);}
static void probe_str(unsigned rva,const char*label){
 const char*p=(const char*)(g_base+rva);
 if(IsBadReadPtr(p,32)){lg("%s rva=0x%X unreadable\n",label,rva);return;}
 char buf[64]={}; memcpy(buf,p,63); lg("%s rva=0x%X \"%s\"\n",label,rva,buf);
}
static DWORD WINAPI run(LPVOID){
 g_base=(unsigned char*)FH4PlatformGameBase();
 lg("probe base=%p\n",g_base);
 probe_str(0x552D498,"EngineRPM"); probe_str(0x552D518,"TurboRPM");
 probe_str(0x55015B0,"BackfireLevels query"); probe_str(0x5500980,"exhaust locator");
 probe_str(0x5362E94,"controllerrumble"); probe_str(0x554B1D4,"VibrationType");
 void** global=(void**)(g_base+0x7F7C7C0);
 lg("CDatabase global=%p obj=%p\n",global,*global);
 if(*global&&!IsBadReadPtr(*global,0x50)){void**vt=*(void***)*global;lg("CDatabase vtable=%p slot9=%p\n",vt,vt[9]);}
 lg("xinput1_3 module=%p dinput8 module=%p hid=%p\n",GetModuleHandleW(L"xinput1_3.dll"),GetModuleHandleW(L"dinput8.dll"),LoadLibraryW(L"hid.dll"));
 FH4_STAGE("probe-done idle"); lg("unknowns: player car chain for car+0x7C58 part levels, throttle/clutch/gear fields, live boost field, rumble dispatch vtable, DualSense HID enumeration\n");
 return 0;
}
extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir){ fh4log::init_start("probe",mods_dir);
 std::string d=mods_dir; g_log=std::wstring(d.begin(),d.end())+L"\\probe.log";
 FILE*f=_wfopen(g_log.c_str(),L"w"); if(f){fprintf(f,"probe init (read-only)\n");fclose(f);}
 FH4_STAGE("probe-thread-start"); HANDLE t=CreateThread(nullptr,0,run,nullptr,0,nullptr); if(t)CloseHandle(t); fh4log::init_end();
}
extern "C" __declspec(dllexport) void FH4ModShutdown(){}
BOOL WINAPI DllMain(HINSTANCE,DWORD,LPVOID){return TRUE;}
