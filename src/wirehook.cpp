#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
static std::wstring g_log; static unsigned char* g_base;
typedef void* (*WireFn)(void*,const char*,void*);
static WireFn g_orig;
static void lg(const char* fmt,...){FILE*f=_wfopen(g_log.c_str(),L"a");if(!f)return;va_list ap;va_start(ap,fmt);vfprintf(f,fmt,ap);va_end(ap);fclose(f);}
#include <cstdarg>
static void* hook(void* page,const char* name,void* trans){
 const char* t="?"; if(trans && !IsBadReadPtr(trans,8)){ const char* p=*(const char**)trans; if(p && !IsBadReadPtr(p,1)) t=p; }
 lg("wire page=%p name=%s trans=%s\n",page,name?name:"?",t);
 void* r=g_orig(page,name,trans);
 static void* done=nullptr;
 if(name && strncmp(name,"PART_Button_Home_",17)==0 && done!=page){
   done=page;
   lg("wiring Mods tile on page %p\n",page);
   g_orig(page,"PART_Button_Home_Mods",g_base+0x73B26A8);
 }
 return r;
}
static DWORD WINAPI run(LPVOID){
 g_base=(unsigned char*)GetModuleHandleW(nullptr);
 unsigned char* stub=nullptr;
 for(uintptr_t hint=(uintptr_t)g_base+0x10000000; hint<(uintptr_t)g_base+0x70000000 && !stub; hint+=0x1000000)
   stub=(unsigned char*)VirtualAlloc((void*)hint,64,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
 if(!stub){lg("stub alloc failed\n");return 0;}
 stub[0]=0xFF;stub[1]=0x25;*(int*)(stub+2)=0;*(void**)(stub+6)=(void*)hook;
 g_orig=(WireFn)(g_base+0x1F7A470);
 DWORD sites[]={0x1af977f,0x1afb3a5,0x1afb3bb,0x1afb3fb,0x1afb411,0x1afb451,0x1bfefba,0x1bfefd0,0x1bfefe6,0x1bfeffc,0x1bff012,0x1bff028,0x1bff03e,0x1bff087,0x1bff0d0,0x1bff0e6,0x1bff0fc,0x1bff112,0x1bff187,0x1bff236,0x1c6d3df,0x1c6d407,0x1c6d41d,0x1c6d433,0x1c6d449,0x1c6d45f,0x1c6d475,0x1c6d48b,0x1cbc6d0,0x1d81f17,0x1d81f2d,0x1d81f43,0x1d81f59,0x1d81f6f,0x1d81f85,0x1d81f9b,0x1d81fb1,0x1d81fc7,0x1d81feb,0x1d8200e,0x1d82036,0x1ea6715,0x1ea672b,0x1ea6741,0x1ea6757,0x1ee2912};
 int n=0;
 for(DWORD st: sites){ unsigned char* p=g_base+st; if(p[0]!=0xE8) continue;
   DWORD old; VirtualProtect(p,5,PAGE_EXECUTE_READWRITE,&old);
   *(int*)(p+1)=(int)((stub)-(p+5)); VirtualProtect(p,5,old,&old); n++; }
 lg("wirehook installed via %d call sites stub=%p\n",n,stub); return 0;
}
extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir){
 std::string d=mods_dir; g_log=std::wstring(d.begin(),d.end())+L"\\wirehook.log";
 FILE*f=_wfopen(g_log.c_str(),L"w"); if(f){fprintf(f,"wirehook init\n");fclose(f);}
 HANDLE t=CreateThread(nullptr,0,run,nullptr,0,nullptr); if(t)CloseHandle(t);
}
BOOL WINAPI DllMain(HINSTANCE,DWORD,LPVOID){return TRUE;}
