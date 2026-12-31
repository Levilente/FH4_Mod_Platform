// LiveryMod FH4: PNGs in fh4-mods\liverymod -> SQL decal rows.
// Modelbin conversion is NOT done here: a matching <name>.modelbin next to
// the PNG (or already in mediapc\Livery\Decals) is required for the texture.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include "fh4_log.h"
#include "fh4_platform_api.h"
static std::wstring g_log,g_dir;
static void lg(const char*fmt,...){FILE*f=_wfopen(g_log.c_str(),L"a");if(!f)return;va_list a;va_start(a,fmt);vfprintf(f,fmt,a);va_end(a);fclose(f);}
#include <cstdarg>
static unsigned hash_name(const std::string&s){unsigned h=2166136261u;for(char c:s){h^=(unsigned char)c;h*=16777619u;}return h;}
extern "C" __declspec(dllexport) void FH4ModInit(const char* mods_dir){ fh4log::init_start("liverymod",mods_dir);
 std::string d=mods_dir; g_dir=std::wstring(d.begin(),d.end());
 g_log=g_dir+L"\\liverymod.log"; FILE*f=_wfopen(g_log.c_str(),L"w"); if(f){fprintf(f,"liverymod init\n");fclose(f);}
 std::wstring folder=g_dir+L"\\liverymod"; CreateDirectoryW(folder.c_str(),nullptr);
 FH4PlatformRegister("LiveryMod","1.0.0");
 static const int makes[]={
#include "livery_makes.inc"
 };
 WIN32_FIND_DATAW fd; HANDLE h=FindFirstFileW((folder+L"\\*.png").c_str(),&fd); int count=0;
 std::wstring sqlpath=g_dir+L"\\liverymod.sql"; FILE*sf=_wfopen(sqlpath.c_str(),L"w");
 if(h!=INVALID_HANDLE_VALUE){do{
  std::wstring wname=fd.cFileName; std::string name(wname.begin(),wname.end());
  std::string stem=name.substr(0,name.size()-4);
  int id=20000+(hash_name(stem)%70000);
  char sql[1024];
  _snprintf(sql,sizeof(sql),"INSERT OR REPLACE INTO Livery_Decals (ID,Filename,DisplayName,AlphaSort) VALUES (%d,'GAME:\\Media\\Livery\\Decals\\%s.modelbin','%s','')",id,stem.c_str(),stem.c_str());
  FH4PlatformAddSql(sql); if(sf)fprintf(sf,"%s;\n",sql);
  int mi=0; for(int make:makes){ mi++;
   _snprintf(sql,sizeof(sql),"INSERT OR REPLACE INTO Livery_DecalsSortOrder (ID,MakeID,Sequence,Livery_DecalID) VALUES (%d,%d,9999,%d)",900000000+id*1000+mi,make,id);
   FH4PlatformAddSql(sql); if(sf)fprintf(sf,"%s;\n",sql);
  }
  lg("decal %s id=%d (needs %s.modelbin in mediapc\\Livery\\Decals)\n",name.c_str(),id,stem.c_str()); count++;
 }while(FindNextFileW(h,&fd));FindClose(h);}
 if(sf)fclose(sf);
 fh4log::init_end(); lg("liverymod: %d PNGs, SQL queued=%s, written liverymod.sql\n",count,"yes");
}
extern "C" __declspec(dllexport) void FH4ModShutdown(){}
BOOL WINAPI DllMain(HINSTANCE,DWORD,LPVOID){return TRUE;}
