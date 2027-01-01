// Internal interface between platform.cpp and dualsense_platform.cpp.
// Not part of the mod API (fh4_platform_api.h). Hidden visibility keeps
// these out of the --export-all-symbols export list.
#pragma once
#include <windows.h>

#define FH4_DS_INTERNAL __attribute__((visibility("hidden")))

// Implemented in platform.cpp (wraps plat_log / set_stage so DualSense
// lines interleave correctly in platform.log). Callers include the
// "dualsense: " prefix and the trailing newline themselves.
FH4_DS_INTERNAL void fh4_ds_log(const char* fmt, ...);
FH4_DS_INTERNAL void fh4_ds_stage(const char* stage);

// Implemented in dualsense_platform.cpp. fh4_ds_start is called once
// from the loader thread (probe_thread), never from DllMain; it reads
// platform.ini [dualsense], registers the dualsense.* commands and
// spawns the DualSense thread. Safe with no DualSense present.
FH4_DS_INTERNAL void fh4_ds_start(const wchar_t* mods_dir,
                                  const wchar_t* game_dir);
// F9 hot reload: drop output claims / callbacks / icon sets whose code
// or owner lives in one of the unloading mod DLLs, before they unload.
// dll_names are the unloading DLL file names (e.g. L"dualsense.dll");
// claims/icon sets are matched by mod name against the DLL basename,
// callbacks by function-pointer module.
FH4_DS_INTERNAL void fh4_ds_hot_reload(HMODULE* unloading,
                                       const wchar_t** dll_names, int count);
