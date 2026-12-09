// BTStudioIO_nofocus.dll (x86): loaded into a hidden game before the game's own code runs, it keeps the game from
// taking the foreground (the keyboard focus) from the user's desktop (docs/retail-design.md 6, "Focus").
//
// BTStudioIO_start.exe queues LoadLibraryW of this DLL as an APC on the game's main thread while the game is still
// suspended, so DllMain runs on that thread during the loader's start-up, before WinMain creates a window.
//
// Why: about 0.8 s after its start the game calls SetFocus on its hidden main window, and about 0.5 s later activates
// it again. Windows moves the foreground to the game whenever the game's process may set the foreground, and whether
// it may depends on the processes that started it (the Studio, its terminal or their parents) and on the user's last
// input, not on anything the Studio controls. Two guards, both inside the game:
//  - LockSetForegroundWindow(LSFW_LOCK): when the game may set the foreground, it locks it instead, so none of its
//    calls can move the foreground and the user's window keeps the keyboard. When the game may not set the
//    foreground the call fails, and the game cannot take it anyway. The lock ends with the game's process (the user's
//    Alt key or a click into another window lifts it too, as Windows documents; other programs cannot move the
//    foreground by themselves meanwhile).
//  - a WH_CBT hook on this thread alone (hmod NULL: nothing is loaded into any other process) that refuses
//    HCBT_ACTIVATE, so no window of the game's main thread is ever activated, even within the game. Alone it is not
//    enough: Windows moves the foreground before it asks the hook, and the foreground is then left empty.
// Nothing else in the game changes.
//
// When the hook is in place it sets the event named by BTS_RETAIL_NOFOCUS_EVENT, which the Studio waits for before it
// lets the game run on; without the event the Studio ends the game.
#include <windows.h>

static HHOOK g_hook;

static LRESULT CALLBACK cbt(int code, WPARAM wparam, LPARAM lparam) {
    if (code == HCBT_ACTIVATE) return 1;  // refused: the window is not activated
    return CallNextHookEx(g_hook, code, wparam, lparam);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(inst);
    LockSetForegroundWindow(LSFW_LOCK);  // fails, harmlessly, when the game may not set the foreground
    g_hook = SetWindowsHookExW(WH_CBT, cbt, NULL, GetCurrentThreadId());
    if (!g_hook) return FALSE;
    wchar_t name[128];
    DWORD n = GetEnvironmentVariableW(L"BTS_RETAIL_NOFOCUS_EVENT", name, 128);
    if (n && n < 128) {
        HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
        if (e) {
            SetEvent(e);
            CloseHandle(e);
        }
    }
    return TRUE;
}
