// FH4 logging standard (docs/logging.md): every mod logs timestamped
// INIT-START / INIT-END, STAGE before/after each risky step, and reports
// its stage to the platform so the heartbeat/watchdog in platform.log
// names the exact mod+stage when anything stalls. No guessing.
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <string>
#include "fh4_platform_api.h"
namespace fh4log {
static std::string g_path; static const char* g_mod="mod";
static inline void ts(char* b,size_t n){ SYSTEMTIME s; GetLocalTime(&s);
  _snprintf(b,n,"%02d:%02d:%02d.%03d",s.wHour,s.wMinute,s.wSecond,s.wMilliseconds); }
static inline void line(const char* fmt,...){ if(g_path.empty())return;
  FILE* f=fopen(g_path.c_str(),"a"); if(!f)return; char t[32]; ts(t,sizeof t);
  fprintf(f,"[%s] [%s] ",t,g_mod); va_list a; va_start(a,fmt); vfprintf(f,fmt,a); va_end(a);
  fflush(f); fclose(f); }
static inline void stage(const char* s){ line("STAGE %s\n",s);
  FH4PlatformStage(g_mod,s); }
static inline void init_start(const char* mod,const char* mods_dir){
  g_mod=mod; g_path=std::string(mods_dir)+"\\"+mod+".log";
  FILE* f=fopen(g_path.c_str(),"w"); if(f)fclose(f);
  line("INIT-START\n"); stage("init-start"); }
static inline void init_end(){ stage("init-end"); line("INIT-END ok\n"); }
}
#define FH4_STAGE(s) fh4log::stage(s)
