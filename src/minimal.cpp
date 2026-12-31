// Probe 0.1.3: forwarder-only xinput1_3 proxy. No thread, no file IO,
// no code runs except DllMain returning TRUE. Isolates whether the
// legal-screen hang comes from our code or from the DLL's presence.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
extern "C" __declspec(dllexport) BOOL WINAPI FH4ProbeDllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
