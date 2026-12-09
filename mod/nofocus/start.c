// BTStudioIO_start.exe (x86): makes a suspended 32-bit game load BTStudioIO_nofocus.dll on its main thread before
// the game's own code runs (docs/retail-design.md 6, "Focus").
//
//   BTStudioIO_start.exe <game pid> <main thread id> <BTStudioIO_nofocus.dll>
//
// The Studio (64-bit) creates the game suspended, runs this, then resumes the game. This writes the DLL's path into
// the game and queues LoadLibraryW as a user APC on the main thread: the thread runs it during the loader's start-up,
// before the game's entry point. It is 32-bit because the APC routine must be the 32-bit LoadLibraryW, which is at
// the same address in every 32-bit process of the session (kernel32 is a known DLL). Exit code 0 when the APC is
// queued; otherwise the step that failed (2 arguments, 3 the process, 4 the thread, 5 the path, 6 the APC, 7 the DLL
// does not load as a 32-bit library). The DLL is checked here first because the game would run on without it.
#include <windows.h>
#include <stdlib.h>
#include <wchar.h>

int wmain(int argc, wchar_t** argv) {
    if (argc != 4) return 2;
    const DWORD pid = wcstoul(argv[1], NULL, 10), tid = wcstoul(argv[2], NULL, 10);
    const wchar_t* dll = argv[3];
    // Mapped as an image without running its code: a missing, damaged or 64-bit file fails here, before the game runs.
    HMODULE probe = LoadLibraryExW(dll, NULL, DONT_RESOLVE_DLL_REFERENCES);
    if (!probe) return 7;
    FreeLibrary(probe);
    HANDLE process = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_WRITE, FALSE, pid);
    if (!process) return 3;
    HANDLE thread = OpenThread(THREAD_SET_CONTEXT, FALSE, tid);
    if (!thread) return 4;
    const SIZE_T bytes = (wcslen(dll) + 1) * sizeof(wchar_t);
    // Left in the game: a few hundred bytes for the game's lifetime.
    void* remote = VirtualAllocEx(process, NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote || !WriteProcessMemory(process, remote, dll, bytes, NULL)) return 5;
    PAPCFUNC load = (PAPCFUNC)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
    if (!load || !QueueUserAPC(load, thread, (ULONG_PTR)remote)) return 6;
    CloseHandle(thread);
    CloseHandle(process);
    return 0;
}
