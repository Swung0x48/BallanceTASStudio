// The bounded read at RVA 0x28E1 of the 2002 physics_RT.dll, in the retail game (docs/retail-design.md 2 "Image
// patches"; docs/engine.md 8.5).
//
// Site and bytes from engine/host/x86p2002/phys2002.cpp kPatches (Studio commit 3542403):
//   100028D1  lea eax, [esp+78h]; mov ecx, esi; push eax; push 2; mov [esp+80h], ebx
//   100028E1  E8 92 69 00 00     call CKBehavior::GetLocalParameterValue
// Physicalize reads its local 2, "Concave Count" (an int), into its own argument slot. In the legacy three-local
// instance that local is the 12-byte Shift Mass Center vector, so the full copy writes 8 bytes past the slot into the
// caller's frame. The call goes to concave_read instead, which gives the int the same first 4 bytes and writes
// nothing else. The host's shim (S_Behavior::GetLocalIntValue) sits over the Ballanced classes; this one calls the
// retail CK2.dll through the Virtools SDK, with the same logic.
#include "record.hpp"

#include "CKAll.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <vector>

namespace btsio {
namespace {
constexpr uint32_t kConcaveReadRva = 0x28E1;
const unsigned char kConcaveReadOrig[5] = {0xE8, 0x92, 0x69, 0x00, 0x00};

// CKBehavior::GetLocalParameterValue(int pos, void *buf) is thiscall with two stack arguments the callee removes;
// __fastcall takes the object in ecx, ignores edx and removes the same two.
CKERROR __fastcall concave_read(CKBehavior *self, void *, int pos, void *out) {
    CKParameterLocal *local = self->GetLocalParameter(pos);
    const int size = local ? local->GetDataSize() : 0;
    if (size <= static_cast<int>(sizeof(int))) return self->GetLocalParameterValue(pos, out);
    std::vector<unsigned char> value(static_cast<size_t>(size));
    const CKERROR result = local->GetValue(value.data());
    if (result == CK_OK) std::memcpy(out, value.data(), sizeof(int));
    return result;
}
}  // namespace

bool apply_bound_read(unsigned char *base, std::string &error) {
    if (!base) {
        error = "physics_RT.dll is not loaded";
        return false;
    }
    unsigned char *site = base + kConcaveReadRva;
    if (std::memcmp(site, kConcaveReadOrig, sizeof(kConcaveReadOrig))) {
        error = "unexpected code at Physicalize's Concave Count read (RVA 0x28E1)";
        return false;
    }
    unsigned char code[5] = {0xE8};
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(&concave_read) -
                                             reinterpret_cast<intptr_t>(site + 5));
    std::memcpy(code + 1, &rel, 4);
    DWORD old = 0;
    if (!VirtualProtect(site, sizeof(code), PAGE_EXECUTE_READWRITE, &old)) {
        error = "VirtualProtect failed at RVA 0x28E1";
        return false;
    }
    std::memcpy(site, code, sizeof(code));
    VirtualProtect(site, sizeof(code), old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, sizeof(code));
    return true;
}

}  // namespace btsio
