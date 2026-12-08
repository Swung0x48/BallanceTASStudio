// The foreground hand-back. Ported from Ballrain BallrainIO/src/BallrainIO.cpp (commit 62cc8b1): IsCloaked,
// PickForegroundTarget, ProcessImage's use and ReturnForeground, with the log line returned instead of written.
//
// Player.exe activates its (hidden) main window at start-up, before any mod is loaded, and Windows lets the new
// process take the foreground, so the keyboard goes to an invisible window. The process holding the foreground may
// always give it away: when this process owns the foreground window and that window is hidden, hand it to the first
// window in z-order that the user could have been using. Window management only: no game state is read or written.
#include "record.hpp"

#include <windows.h>

#include <cstdio>

namespace btsio {
namespace {
bool is_cloaked(HWND hwnd) {
    using DwmGetWindowAttributeFn = HRESULT(WINAPI *)(HWND, DWORD, PVOID, DWORD);
    static DwmGetWindowAttributeFn fn = [] {
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        return dwm ? reinterpret_cast<DwmGetWindowAttributeFn>(GetProcAddress(dwm, "DwmGetWindowAttribute")) : nullptr;
    }();
    DWORD cloaked = 0;
    return fn && fn(hwnd, 14 /* DWMWA_CLOAKED */, &cloaked, sizeof(cloaked)) == S_OK && cloaked != 0;
}

HWND pick_target() {
    const DWORD self = GetCurrentProcessId();
    int n = 0;
    for (HWND h = GetTopWindow(nullptr); h && n < 4096; h = GetWindow(h, GW_HWNDNEXT), ++n) {
        if (!IsWindowVisible(h) || IsIconic(h)) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == self || pid == 0) continue;
        const LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
        if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)) continue;
        if (GetWindow(h, GW_OWNER) && !(ex & WS_EX_APPWINDOW)) continue;
        RECT r = {};
        if (!GetWindowRect(h, &r) || r.right <= r.left || r.bottom <= r.top || is_cloaked(h)) continue;
        return h;
    }
    return nullptr;
}
}  // namespace

std::string return_foreground() {
    HWND fg = GetForegroundWindow();
    DWORD fg_pid = 0;
    if (!fg || !GetWindowThreadProcessId(fg, &fg_pid) || fg_pid != GetCurrentProcessId()) return {};
    if (IsWindowVisible(fg)) return {};   // a visible game window: the user may have clicked into it
    HWND target = pick_target();
    if (!target) target = GetShellWindow();
    const BOOL ok = target && SetForegroundWindow(target);
    DWORD now_pid = 0;
    if (HWND now = GetForegroundWindow()) GetWindowThreadProcessId(now, &now_pid);
    char line[128];
    std::snprintf(line, sizeof(line), "focus: foreground handed back: %s (foreground now %s)", ok ? "ok" : "failed",
                  now_pid == GetCurrentProcessId() ? "this game" : "another process");
    return line;
}

}  // namespace btsio
