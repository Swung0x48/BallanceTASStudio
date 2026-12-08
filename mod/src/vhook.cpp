// Vtable slot 5 swap for the time and input managers' PreProcess (vhook.hpp).
#include "vhook.hpp"

#include "CKAll.h"

#include <windows.h>

namespace btsio {
namespace {
constexpr int kPreProcessSlot = 5;

// PreProcess is a thiscall member with no argument: as __fastcall the object comes in ecx and edx is unused, and
// neither cleans a stack argument, so the two conventions are the same call.
using PreProcessFn = CKERROR(__fastcall *)(CKBaseManager *self, void *edx);

struct Slot {
    void **slot = nullptr;
    PreProcessFn original = nullptr;
};
// The hooks are reached from the game's virtual call, which carries no context of ours: one listener per process,
// the mod's only one.
Slot g_time, g_input;
PreProcessListener *g_listener = nullptr;

CKERROR __fastcall time_detour(CKBaseManager *self, void *edx) {
    if (g_listener) g_listener->time_before();
    const CKERROR r = g_time.original(self, edx);
    if (g_listener) g_listener->time_after();
    return r;
}

CKERROR __fastcall input_detour(CKBaseManager *self, void *edx) {
    const CKERROR r = g_input.original(self, edx);
    if (g_listener) g_listener->input_after();
    return r;
}

bool write_slot(void **slot, void *value) {
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old)) return false;
    *slot = value;
    VirtualProtect(slot, sizeof(void *), old, &old);
    return true;
}

std::string module_of(const void *code) {
    HMODULE m = nullptr;
    char path[MAX_PATH] = {};
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<const char *>(code), &m) ||
        !GetModuleFileNameA(m, path, MAX_PATH))
        return "?";
    const char *name = path;   // the file name only: the log goes to the core, which may show it
    for (const char *p = path; *p; ++p)
        if (*p == '\\' || *p == '/') name = p + 1;
    return name;
}

bool swap(Slot &s, CKBaseManager *manager, void *detour, const char *what, std::string &info, std::string &error) {
    if (!manager) {
        error = std::string("no ") + what + " manager";
        return false;
    }
    void **vtable = *reinterpret_cast<void ***>(manager);
    s.slot = vtable + kPreProcessSlot;
    s.original = reinterpret_cast<PreProcessFn>(*s.slot);
    if (!write_slot(s.slot, detour)) {
        error = std::string("cannot write the ") + what + " manager's vtable";
        s.slot = nullptr;
        return false;
    }
    info += std::string(info.empty() ? "" : ", ") + what + " PreProcess in " + module_of(s.original);
    return true;
}
}  // namespace

bool install_preprocess_hooks(CKBaseManager *time, CKBaseManager *input, PreProcessListener *listener,
                              std::string &info, std::string &error) {
    g_listener = listener;
    if (!swap(g_time, time, reinterpret_cast<void *>(&time_detour), "time", info, error)) return false;
    if (!swap(g_input, input, reinterpret_cast<void *>(&input_detour), "input", info, error)) {
        remove_preprocess_hooks();
        return false;
    }
    return true;
}

void remove_preprocess_hooks() {
    for (Slot *s : {&g_time, &g_input})
        if (s->slot) {
            write_slot(s->slot, reinterpret_cast<void *>(s->original));
            s->slot = nullptr;
        }
    g_listener = nullptr;
}

}  // namespace btsio
