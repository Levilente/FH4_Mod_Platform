#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <string>
static std::wstring g_dir;
static DWORD WINAPI run(LPVOID){
 unsigned char* base=(unsigned char*)GetModuleHandleW(nullptr);
 DWORD pe=*(DWORD*)(base+0x3C); DWORD sz=*(DWORD*)(base+pe+24+56);
 int chunk=40*1024*1024; int idx=0;
 for(DWORD off=0;off<sz;off+=chunk,idx++){
   DWORD n=sz-off> (DWORD)chunk?chunk:sz-off;
   wchar_t path[512]; wsprintfW(path,L"%s\\memdump_%02d.bin",g_dir.c_str(),idx);
   FILE*f=_wfopen(path,L"wb"); if(f){fwrite(base+off,1,n,f);fclose(f);}
 }
 FILE*f=_wfopen((g_dir+L"\\memdump.log").c_str(),L"w");
 if(f){fprintf(f,"base=%p size=%lu chunks=%d\n",base,sz,idx);fclose(f);}
 return 0;
}
extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir){
 std::string d=mods_dir; g_dir=std::wstring(d.begin(),d.end());
 HANDLE t=CreateThread(nullptr,0,run,nullptr,0,nullptr); if(t)CloseHandle(t);
}
BOOL WINAPI DllMain(HINSTANCE,DWORD,LPVOID){return TRUE;}
