// fh4mod CLI: talk to the FH4 Mod Platform command pipe.
// Usage: fh4mod <pid> list | fh4mod <pid> <command>
#include <windows.h>
#include <cstdio>
#include <cstring>
int main(int argc,char**argv){
 if(argc<3){ printf("usage: fh4mod <pid> list|<command>\n"); return 2; }
 char pipe[128]; _snprintf(pipe,sizeof pipe,"\\\\.\\pipe\\fh4mod-%s",argv[1]);
 HANDLE h=CreateFileA(pipe,GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,0,nullptr);
 if(h==INVALID_HANDLE_VALUE){ printf("error: cannot open %s (err %lu)\n",pipe,GetLastError()); return 1; }
 DWORD mode=PIPE_READMODE_MESSAGE; SetNamedPipeHandleState(h,&mode,nullptr,nullptr);
 DWORD w=0; WriteFile(h,argv[2],(DWORD)strlen(argv[2]),&w,nullptr);
 char buf[4096]; DWORD r=0;
 if(ReadFile(h,buf,sizeof(buf)-1,&r,nullptr)&&r){ buf[r]=0; printf("%s\n",buf); }
 CloseHandle(h); return 0;
}
