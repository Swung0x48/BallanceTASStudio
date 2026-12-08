// Ballance TAS Studio x86p2002: load the ORIGINAL 2002 physics_RT.dll into the 32-bit engine (phys2002.h).
// Ported from Ballrain headless/src/phys2002.cpp at commit fc40c8e: the shims, the import resolution, the ball-pair
// hook and the contact observers are Ballrain's; the selection by environment variables, the switchable ball key and
// the rollback of a failed load are left out (a failed load ends the engine process).
#include "phys2002.h"
#include "ivp2002.h"

#include "CKAll.h"

#include <windows.h>
#include <bcrypt.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <new>
#include <string>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

#if !defined(_M_IX86)
#error "the 2002 physics_RT.dll is a 32-bit x86 DLL: build the engine for x86"
#endif

extern "C" int g_bts_phys2002_active = 0;   // CKIpionManager::GetManager returns NULL while set

namespace {
const CKGUID kPhysicsManagerGuid(0x6BED328B, 0x141F5148);   // TT_PHYSICS_MANAGER_GUID

template <class M> void *code_of(M m) {
    static_assert(sizeof(M) == sizeof(void *), "single-inheritance member pointer expected");
    void *p;
    std::memcpy(&p, &m, sizeof(p));
    return p;
}

// ---- thiscall shims with the retail (Virtools SDK 2.1) signatures over the Ballanced CK2 / VxMath ----
struct S_ObjectDeclaration {
    CKObjectDeclaration *me() { return reinterpret_cast<CKObjectDeclaration *>(this); }
    void SetCreationFunction(long (*f)(CKBehaviorPrototype **)) { me()->SetCreationFunction(reinterpret_cast<CKDLL_CREATEPROTOFUNCTION>(f)); }
    void SetVersion(unsigned long v) { me()->SetVersion(v); }
    void SetAuthorName(char *n) { me()->SetAuthorName(n); }
    void SetAuthorGuid(CKGUID g) { me()->SetAuthorGuid(g); }
    void SetGuid(CKGUID g) { me()->SetGuid(g); }
    void SetType(int t) { me()->SetType(t); }
    void SetCategory(char *c) { me()->SetCategory(c); }
    void SetDescription(char *d) { me()->SetDescription(d); }
    void SetCompatibleClassId(long c) { me()->SetCompatibleClassId(c); }
};
struct S_BehaviorPrototype {
    CKBehaviorPrototype *me() { return reinterpret_cast<CKBehaviorPrototype *>(this); }
    void SetBehaviorCallbackFct(long (*f)(const CKBehaviorContext &), unsigned long mask, void *arg) {
        me()->SetBehaviorCallbackFct(reinterpret_cast<CKBEHAVIORCALLBACKFCT>(f), mask, arg);
    }
    void SetBehaviorFlags(CK_BEHAVIOR_FLAGS f) { me()->SetBehaviorFlags(f); }
    void SetFunction(int (*f)(const CKBehaviorContext &)) { me()->SetFunction(reinterpret_cast<CKBEHAVIORFCT>(f)); }
    void SetFlags(CK_BEHAVIORPROTOTYPE_FLAGS f) { me()->SetFlags(f); }
    int DeclareLocalParameter(char *n, CKGUID g, char *d) { return me()->DeclareLocalParameter(n, g, static_cast<CKSTRING>(d)); }
    int DeclareSetting(char *n, CKGUID g, char *d) { return me()->DeclareSetting(n, g, static_cast<CKSTRING>(d)); }
};
struct S_Behavior {
    CKBehavior *me() { return reinterpret_cast<CKBehavior *>(this); }
    void ActivateInput(int p, int a) { me()->ActivateInput(p, a); }
    CKBeObject *GetTarget() { return me()->GetTarget(); }
    long GetLocalParameterValue(int p, void *b) { return me()->GetLocalParameterValue(p, b); }
    int IsInputActive(int p) { return me()->IsInputActive(p); }
    int AddOutput(char *n) { return me()->AddOutput(n); }
    long DeleteOutput(int p) { return me()->DeleteOutput(p); }
    int GetOutputCount() { return me()->GetOutputCount(); }
    CKBeObject *GetOwner() { return me()->GetOwner(); }
    long SetLocalParameterValue(int p, const void *b, int s) { return me()->SetLocalParameterValue(p, b, s); }
    long GetInputParameterValue(int p, void *b) { return me()->GetInputParameterValue(p, b); }
    void ActivateOutput(int p, int a) { me()->ActivateOutput(p, a); }
    long SetOutputParameterValue(int p, const void *b, int s) { return me()->SetOutputParameterValue(p, b, s); }
    CKObject *GetInputParameterObject(int p) { return me()->GetInputParameterObject(p); }
    void *GetInputParameterReadDataPtr(int p) { return me()->GetInputParameterReadDataPtr(p); }
    CKParameterIn *GetInputParameter(int p) { return me()->GetInputParameter(p); }
    CKParameterIn *CreateInputParameter(char *n, CKGUID g) { return me()->CreateInputParameter(n, g); }
    CKParameterIn *RemoveInputParameter(int p) { return me()->RemoveInputParameter(p); }
    int GetInputParameterCount() { return me()->GetInputParameterCount(); }
    long SetOutputParameterObject(int p, CKObject *o) { return me()->SetOutputParameterObject(p, o); }
    int IsOutputActive(int p) { return me()->IsOutputActive(p); }
    // GetLocalParameterValue into an int: at most sizeof(int) bytes, the first ones of the value (only the patched
    // call site below uses it).
    long GetLocalIntValue(int p, void *b) {
        CKParameterLocal *local = me()->GetLocalParameter(p);
        const int size = local ? local->GetDataSize() : 0;
        if (size <= static_cast<int>(sizeof(int))) return me()->GetLocalParameterValue(p, b);
        std::vector<unsigned char> value(size);
        const long result = local->GetValue(value.data());
        if (result == CK_OK) std::memcpy(b, value.data(), sizeof(int));
        return result;
    }
};
struct S_Context {
    CKContext *me() { return reinterpret_cast<CKContext *>(this); }
    CKBaseManager *GetManagerByGuid(CKGUID g) { return me()->GetManagerByGuid(g); }
    CKAttributeManager *GetAttributeManager() { return me()->GetAttributeManager(); }
    long OutputToConsole(char *s, int beep) { return me()->OutputToConsole(s, beep); }
    long RegisterNewManager(CKBaseManager *m) { return me()->RegisterNewManager(m); }
    int IsReseted() { return me()->IsReseted(); }
    long DestroyObject(CKObject *o, unsigned long f, CKDependencies *d) { return me()->DestroyObject(o, f, d); }
    CKTimeManager *GetTimeManager() { return me()->GetTimeManager(); }
    const XObjectPointerArray &GetObjectListByType(long c, int derived) { return me()->GetObjectListByType(c, derived); }
};
struct S_BeObject {
    CKBeObject *me() { return reinterpret_cast<CKBeObject *>(this); }
    CKParameterOut *GetAttributeParameter(int t) { return me()->GetAttributeParameter(t); }
    int GetAttributeType(int i) { return me()->GetAttributeType(i); }
    int GetAttributeCount() { return me()->GetAttributeCount(); }
};
struct S_AttributeManager {
    CKAttributeManager *me() { return reinterpret_cast<CKAttributeManager *>(this); }
    int GetAttributeTypeByName(char *n) { return me()->GetAttributeTypeByName(n); }
    char *GetAttributeNameByType(int t) { return const_cast<char *>(static_cast<const char *>(me()->GetAttributeNameByType(t))); }
};
struct S_Object {
    void SetName(char *n, int shared) { reinterpret_cast<CKObject *>(this)->SetName(n, shared); }
};
struct S_BaseManager {
    CKBaseManager *Construct(CKContext *c, CKGUID g, char *n) { return ::new (static_cast<void *>(this)) CKBaseManager(c, g, n); }
    void Destruct() { reinterpret_cast<CKBaseManager *>(this)->CKBaseManager::~CKBaseManager(); }
};
struct S_XString {
    XString &Assign(const char *s) { return *reinterpret_cast<XString *>(this) = s; }
    void Destruct() { reinterpret_cast<XString *>(this)->~XString(); }
};
void __cdecl s_CKStoreDeclaration(XObjectDeclarationArray *a, CKObjectDeclaration *d) { CKStoreDeclaration(a, d); }
CKObjectDeclaration *__cdecl s_CreateCKObjectDeclaration(char *n) { return CreateCKObjectDeclaration(n); }
CKBehaviorPrototype *__cdecl s_CreateCKBehaviorPrototypeRunTime(char *n) { return CreateCKBehaviorPrototypeRunTime(n); }
void __cdecl s_CKDestroyObject(CKObject *o, unsigned long f, CKDependencies *d) { CKDestroyObject(o, f, d); }

std::map<std::string, void *> ck_table() {
    std::map<std::string, void *> t;
    t["?CKStoreDeclaration@@YAXPAV?$XArray@PAVCKObjectDeclaration@@@@PAVCKObjectDeclaration@@@Z"] = reinterpret_cast<void *>(&s_CKStoreDeclaration);
    t["?SetCreationFunction@CKObjectDeclaration@@QAEXP6AJPAPAVCKBehaviorPrototype@@@Z@Z"] = code_of(&S_ObjectDeclaration::SetCreationFunction);
    t["?SetVersion@CKObjectDeclaration@@QAEXK@Z"] = code_of(&S_ObjectDeclaration::SetVersion);
    t["?SetAuthorName@CKObjectDeclaration@@QAEXPAD@Z"] = code_of(&S_ObjectDeclaration::SetAuthorName);
    t["?SetAuthorGuid@CKObjectDeclaration@@QAEXUCKGUID@@@Z"] = code_of(&S_ObjectDeclaration::SetAuthorGuid);
    t["?SetGuid@CKObjectDeclaration@@QAEXUCKGUID@@@Z"] = code_of(&S_ObjectDeclaration::SetGuid);
    t["?SetType@CKObjectDeclaration@@QAEXH@Z"] = code_of(&S_ObjectDeclaration::SetType);
    t["?SetCategory@CKObjectDeclaration@@QAEXPAD@Z"] = code_of(&S_ObjectDeclaration::SetCategory);
    t["?SetDescription@CKObjectDeclaration@@QAEXPAD@Z"] = code_of(&S_ObjectDeclaration::SetDescription);
    t["?CreateCKObjectDeclaration@@YAPAVCKObjectDeclaration@@PAD@Z"] = reinterpret_cast<void *>(&s_CreateCKObjectDeclaration);
    t["?SetBehaviorCallbackFct@CKBehaviorPrototype@@QAEXP6AJABUCKBehaviorContext@@@ZKPAX@Z"] = code_of(&S_BehaviorPrototype::SetBehaviorCallbackFct);
    t["?SetBehaviorFlags@CKBehaviorPrototype@@QAEXW4CK_BEHAVIOR_FLAGS@@@Z"] = code_of(&S_BehaviorPrototype::SetBehaviorFlags);
    t["?SetFunction@CKBehaviorPrototype@@QAEXP6AHABUCKBehaviorContext@@@Z@Z"] = code_of(&S_BehaviorPrototype::SetFunction);
    t["?SetFlags@CKBehaviorPrototype@@QAEXW4CK_BEHAVIORPROTOTYPE_FLAGS@@@Z"] = code_of(&S_BehaviorPrototype::SetFlags);
    t["?DeclareLocalParameter@CKBehaviorPrototype@@QAEHPADUCKGUID@@0@Z"] = code_of(&S_BehaviorPrototype::DeclareLocalParameter);
    t["?DeclareSetting@CKBehaviorPrototype@@QAEHPADUCKGUID@@0@Z"] = code_of(&S_BehaviorPrototype::DeclareSetting);
    t["?CreateCKBehaviorPrototypeRunTime@@YAPAVCKBehaviorPrototype@@PAD@Z"] = reinterpret_cast<void *>(&s_CreateCKBehaviorPrototypeRunTime);
    t["?ActivateInput@CKBehavior@@QAEXHH@Z"] = code_of(&S_Behavior::ActivateInput);
    t["?GetManagerByGuid@CKContext@@QAEPAVCKBaseManager@@UCKGUID@@@Z"] = code_of(&S_Context::GetManagerByGuid);
    t["?GetTarget@CKBehavior@@QAEPAVCKBeObject@@XZ"] = code_of(&S_Behavior::GetTarget);
    t["?GetLocalParameterValue@CKBehavior@@QAEJHPAX@Z"] = code_of(&S_Behavior::GetLocalParameterValue);
    t["?IsInputActive@CKBehavior@@QAEHH@Z"] = code_of(&S_Behavior::IsInputActive);
    t["?AddOutput@CKBehavior@@QAEHPAD@Z"] = code_of(&S_Behavior::AddOutput);
    t["?DeleteOutput@CKBehavior@@QAEJH@Z"] = code_of(&S_Behavior::DeleteOutput);
    t["?GetOutputCount@CKBehavior@@QAEHXZ"] = code_of(&S_Behavior::GetOutputCount);
    t["?GetOwner@CKBehavior@@QAEPAVCKBeObject@@XZ"] = code_of(&S_Behavior::GetOwner);
    t["?SetLocalParameterValue@CKBehavior@@QAEJHPBXH@Z"] = code_of(&S_Behavior::SetLocalParameterValue);
    t["?GetInputParameterValue@CKBehavior@@QAEJHPAX@Z"] = code_of(&S_Behavior::GetInputParameterValue);
    t["?ActivateOutput@CKBehavior@@QAEXHH@Z"] = code_of(&S_Behavior::ActivateOutput);
    t["?GetAttributeParameter@CKBeObject@@QAEPAVCKParameterOut@@H@Z"] = code_of(&S_BeObject::GetAttributeParameter);
    t["?GetAttributeTypeByName@CKAttributeManager@@QAEHPAD@Z"] = code_of(&S_AttributeManager::GetAttributeTypeByName);
    t["?GetAttributeManager@CKContext@@QAEPAVCKAttributeManager@@XZ"] = code_of(&S_Context::GetAttributeManager);
    t["?OutputToConsole@CKContext@@QAEJPADH@Z"] = code_of(&S_Context::OutputToConsole);
    t["?SetOutputParameterValue@CKBehavior@@QAEJHPBXH@Z"] = code_of(&S_Behavior::SetOutputParameterValue);
    t["?GetInputParameterObject@CKBehavior@@QAEPAVCKObject@@H@Z"] = code_of(&S_Behavior::GetInputParameterObject);
    t["?GetInputParameterReadDataPtr@CKBehavior@@QAEPAXH@Z"] = code_of(&S_Behavior::GetInputParameterReadDataPtr);
    t["?GetInputParameter@CKBehavior@@QAEPAVCKParameterIn@@H@Z"] = code_of(&S_Behavior::GetInputParameter);
    t["?CreateInputParameter@CKBehavior@@QAEPAVCKParameterIn@@PADUCKGUID@@@Z"] = code_of(&S_Behavior::CreateInputParameter);
    t["?CKDestroyObject@@YAXPAVCKObject@@KPAVCKDependencies@@@Z"] = reinterpret_cast<void *>(&s_CKDestroyObject);
    t["?RemoveInputParameter@CKBehavior@@QAEPAVCKParameterIn@@H@Z"] = code_of(&S_Behavior::RemoveInputParameter);
    t["?GetInputParameterCount@CKBehavior@@QAEHXZ"] = code_of(&S_Behavior::GetInputParameterCount);
    t["?SetName@CKObject@@QAEXPADH@Z"] = code_of(&S_Object::SetName);
    t["?SetOutputParameterObject@CKBehavior@@QAEJHPAVCKObject@@@Z"] = code_of(&S_Behavior::SetOutputParameterObject);
    t["?IsOutputActive@CKBehavior@@QAEHH@Z"] = code_of(&S_Behavior::IsOutputActive);
    t["??1CKBaseManager@@UAE@XZ"] = code_of(&S_BaseManager::Destruct);
    t["?RegisterNewManager@CKContext@@QAEJPAVCKBaseManager@@@Z"] = code_of(&S_Context::RegisterNewManager);
    t["??0CKBaseManager@@QAE@PAVCKContext@@UCKGUID@@PAD@Z"] = code_of(&S_BaseManager::Construct);
    t["?IsReseted@CKContext@@QAEHXZ"] = code_of(&S_Context::IsReseted);
    t["?DestroyObject@CKContext@@QAEJPAVCKObject@@KPAVCKDependencies@@@Z"] = code_of(&S_Context::DestroyObject);
    t["?GetTimeManager@CKContext@@QAEPAVCKTimeManager@@XZ"] = code_of(&S_Context::GetTimeManager);
    t["?GetAttributeNameByType@CKAttributeManager@@QAEPADH@Z"] = code_of(&S_AttributeManager::GetAttributeNameByType);
    t["?GetAttributeType@CKBeObject@@QAEHH@Z"] = code_of(&S_BeObject::GetAttributeType);
    t["?GetAttributeCount@CKBeObject@@QAEHXZ"] = code_of(&S_BeObject::GetAttributeCount);
    t["?GetObjectListByType@CKContext@@QAEABVXObjectPointerArray@@JH@Z"] = code_of(&S_Context::GetObjectListByType);
    t["?SetCompatibleClassId@CKObjectDeclaration@@QAEXJ@Z"] = code_of(&S_ObjectDeclaration::SetCompatibleClassId);
    return t;
}

HMODULE g_module = nullptr;
std::string g_path;

// ---- the ball-pair order compare (IVP_Mindist_Manager, the one `pop0->client_data < pop1->client_data`):
//   100164C1  8B 8D B0 00 00 00   mov ecx, [ebp+0B0h]   ; pop0 (ebp) client_data
//   100164C7  8B 90 B0 00 00 00   mov edx, [eax+0B0h]   ; pop1 (eax) client_data
//   100164CD  3B CA               cmp ecx, edx
//   100164CF  73 06               jae 100164D7          ; else the two synapses swap roles
// The 14 bytes at 164C1 become `call thunk` + 9 nops; the thunk sets the flags of cmp key(pop0), key(pop1) and keeps
// every register the original kept (ecx / edx are dead after the jae on both paths).
constexpr uint32_t kBallRva = 0x164C1;
const unsigned char kBallOriginal[16] = {0x8B, 0x8D, 0xB0, 0x00, 0x00, 0x00, 0x8B, 0x90,
                                         0xB0, 0x00, 0x00, 0x00, 0x3B, 0xCA, 0x73, 0x06};
constexpr size_t kBallPatchLength = 14;
bool g_ball_hooked = false;

// ---- the contact observers. The thunks save EFLAGS, the caller-saved registers and XMM0-7, and the callbacks use
// integer operations only (no x87 instruction: the DLL's arithmetic is x87), with an open-addressed pointer table.
constexpr uint32_t kCpRecalcExitRva = 0x1FFC1;   // pop edi; pop esi; pop ebp; pop ebx; mov esp, ebp; pop ebp; ret
const unsigned char kCpRecalcExitOrig[8] = {0x5F, 0x5E, 0x5D, 0x5B, 0x8B, 0xE5, 0x5D, 0xC3};
constexpr uint32_t kCpCtorExitRva = 0x1AA13;     // mov eax, esi; pop edi; pop esi; pop ebp; pop ebx; add esp, 20h; ret 4
const unsigned char kCpCtorExitOrig[12] = {0x8B, 0xC6, 0x5F, 0x5E, 0x5D, 0x5B, 0x83, 0xC4, 0x20, 0xC2, 0x04, 0x00};
constexpr uint32_t kCpDtorEntryRva = 0x1C230;    // sub esp, 64h; push ebx; push ebp; push esi; mov esi, ecx
const unsigned char kCpDtorEntryOrig[8] = {0x83, 0xEC, 0x64, 0x53, 0x55, 0x56, 0x8B, 0xF1};

// ---- Physicalize's read of its local 2, "Concave Count" (an int), into its own argument slot:
//   100028D1  lea eax, [esp+78h]; mov ecx, esi; push eax; push 2; mov [esp+80h], ebx
//   100028E1  E8 92 69 00 00     call CKBehavior::GetLocalParameterValue
// The legacy instance in Gameplay_Ingame ("physicalize new Ball", the Ball_Paper branch) has three locals and its
// local 2 is the 12-byte Shift Mass Center vector, so the copy runs 8 bytes past the slot into the caller's frame:
// the saved edi of Ballanced's CKBehavior::ExecuteFunction, which is CKBehavior::Execute's `this` (the level-9 crash).
// The call goes to S_Behavior::GetLocalIntValue instead: the int gets the same first 4 bytes and nothing else is written.
constexpr uint32_t kConcaveReadRva = 0x28E1;
const unsigned char kConcaveReadOrig[5] = {0xE8, 0x92, 0x69, 0x00, 0x00};

struct ContactLtSlot {
    const void *cp = nullptr;
    uint32_t normal_bits[3] = {};
    uint32_t point_bits[6] = {};   // 3 x f64 as 6 x u32
};
std::vector<ContactLtSlot> g_contact_lt(256);   // a power of two; grows past half full
size_t g_contact_lt_count = 0;
unsigned char *g_cp_dtor_resume = nullptr;

size_t contact_lt_hash(const void *p, size_t mask) noexcept {
    uint32_t x = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p));
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return static_cast<size_t>(x) & mask;
}

bool f32_bits_finite(uint32_t b) noexcept { return (b & 0x7F800000u) != 0x7F800000u; }
bool f64_bits_finite(uint32_t hi) noexcept { return (hi & 0x7FF00000u) != 0x7FF00000u; }

// SEH-only frame (no objects with destructors): copies the live surf_normal and contact_point_ws.
bool safe_copy_lt(const unsigned char *cp, uint32_t nbits[3], uint32_t pbits[6]) noexcept {
    __try {
        const unsigned char *lt = nullptr;
        std::memcpy(&lt, cp + ivp2002::CP_LT, sizeof(lt));
        if (!lt) return false;
        std::memcpy(nbits, lt + ivp2002::LT_NORMAL, 3 * sizeof(uint32_t));
        std::memcpy(pbits, lt + ivp2002::LT_POINT, 6 * sizeof(uint32_t));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool contact_lt_rehash(size_t new_cap) noexcept {
    try {
        std::vector<ContactLtSlot> next(new_cap);
        const size_t mask = new_cap - 1;
        for (const auto &s : g_contact_lt) {
            if (!s.cp) continue;
            size_t i = contact_lt_hash(s.cp, mask);
            while (next[i].cp != nullptr) i = (i + 1) & mask;
            next[i] = s;
        }
        g_contact_lt.swap(next);
        return true;
    } catch (...) {
        return false;
    }
}
}  // namespace

extern "C" unsigned int __cdecl bts_phys2002_key(void *client_data) {
    return client_data ? static_cast<unsigned int>(static_cast<CKObject *>(client_data)->GetID()) : 0u;
}

extern "C" void __cdecl bts_phys2002_clear_lt(const unsigned char *cp) noexcept {
    if (!cp) return;
    const size_t mask = g_contact_lt.size() - 1;
    size_t i = contact_lt_hash(cp, mask);
    while (g_contact_lt[i].cp != nullptr) {
        if (g_contact_lt[i].cp == cp) {
            --g_contact_lt_count;
            // backward-shift deletion keeps the linear probing invariant without tombstones
            size_t j = (i + 1) & mask;
            while (g_contact_lt[j].cp != nullptr) {
                const size_t home = contact_lt_hash(g_contact_lt[j].cp, mask);
                if (((i - home) & mask) < ((j - home) & mask)) {
                    g_contact_lt[i] = g_contact_lt[j];
                    i = j;
                }
                j = (j + 1) & mask;
            }
            g_contact_lt[i].cp = nullptr;
            return;
        }
        i = (i + 1) & mask;
    }
}

extern "C" void __cdecl bts_phys2002_record_lt(const unsigned char *cp) noexcept {
    uint32_t nbits[3], pbits[6];
    if (!cp || !safe_copy_lt(cp, nbits, pbits)) {
        bts_phys2002_clear_lt(cp);
        return;
    }
    size_t mask = g_contact_lt.size() - 1;
    size_t i = contact_lt_hash(cp, mask);
    while (g_contact_lt[i].cp != nullptr && g_contact_lt[i].cp != cp) i = (i + 1) & mask;
    if (g_contact_lt[i].cp == nullptr) {
        if ((g_contact_lt_count + 1) * 2 > g_contact_lt.size() && contact_lt_rehash(g_contact_lt.size() * 2)) {
            mask = g_contact_lt.size() - 1;
            i = contact_lt_hash(cp, mask);
            while (g_contact_lt[i].cp != nullptr) i = (i + 1) & mask;
        }
        if (g_contact_lt_count + 1 >= g_contact_lt.size()) return;   // the table could not grow
        g_contact_lt[i].cp = cp;
        ++g_contact_lt_count;
    }
    std::memcpy(g_contact_lt[i].normal_bits, nbits, sizeof(nbits));
    std::memcpy(g_contact_lt[i].point_bits, pbits, sizeof(pbits));
}

namespace {
__declspec(naked) void ball_compare_thunk() {
    __asm {
        push eax
        push dword ptr [ebp + 0B0h]
        call bts_phys2002_key
        add esp, 4
        push eax
        mov eax, dword ptr [esp + 4]
        push dword ptr [eax + 0B0h]
        call bts_phys2002_key
        add esp, 4
        mov edx, eax
        pop ecx
        pop eax
        cmp ecx, edx
        ret
    }
}

__declspec(naked) void cp_recalc_exit_thunk() {
    __asm {
        pushfd
        push eax
        push ecx
        push edx
        sub esp, 80h
        movdqu xmmword ptr [esp + 00h], xmm0
        movdqu xmmword ptr [esp + 10h], xmm1
        movdqu xmmword ptr [esp + 20h], xmm2
        movdqu xmmword ptr [esp + 30h], xmm3
        movdqu xmmword ptr [esp + 40h], xmm4
        movdqu xmmword ptr [esp + 50h], xmm5
        movdqu xmmword ptr [esp + 60h], xmm6
        movdqu xmmword ptr [esp + 70h], xmm7
        push edi
        call bts_phys2002_record_lt
        add esp, 4
        movdqu xmm7, xmmword ptr [esp + 70h]
        movdqu xmm6, xmmword ptr [esp + 60h]
        movdqu xmm5, xmmword ptr [esp + 50h]
        movdqu xmm4, xmmword ptr [esp + 40h]
        movdqu xmm3, xmmword ptr [esp + 30h]
        movdqu xmm2, xmmword ptr [esp + 20h]
        movdqu xmm1, xmmword ptr [esp + 10h]
        movdqu xmm0, xmmword ptr [esp + 00h]
        add esp, 80h
        pop edx
        pop ecx
        pop eax
        popfd
        pop edi
        pop esi
        pop ebp
        pop ebx
        mov esp, ebp
        pop ebp
        ret
    }
}

__declspec(naked) void cp_ctor_exit_thunk() {
    __asm {
        pushfd
        push eax
        push ecx
        push edx
        sub esp, 80h
        movdqu xmmword ptr [esp + 00h], xmm0
        movdqu xmmword ptr [esp + 10h], xmm1
        movdqu xmmword ptr [esp + 20h], xmm2
        movdqu xmmword ptr [esp + 30h], xmm3
        movdqu xmmword ptr [esp + 40h], xmm4
        movdqu xmmword ptr [esp + 50h], xmm5
        movdqu xmmword ptr [esp + 60h], xmm6
        movdqu xmmword ptr [esp + 70h], xmm7
        push esi
        call bts_phys2002_clear_lt
        add esp, 4
        movdqu xmm7, xmmword ptr [esp + 70h]
        movdqu xmm6, xmmword ptr [esp + 60h]
        movdqu xmm5, xmmword ptr [esp + 50h]
        movdqu xmm4, xmmword ptr [esp + 40h]
        movdqu xmm3, xmmword ptr [esp + 30h]
        movdqu xmm2, xmmword ptr [esp + 20h]
        movdqu xmm1, xmmword ptr [esp + 10h]
        movdqu xmm0, xmmword ptr [esp + 00h]
        add esp, 80h
        pop edx
        pop ecx
        pop eax
        popfd
        mov eax, esi
        pop edi
        pop esi
        pop ebp
        pop ebx
        add esp, 20h
        ret 4
    }
}

__declspec(naked) void cp_dtor_entry_thunk() {
    __asm {
        pushfd
        push eax
        push ecx
        push edx
        sub esp, 80h
        movdqu xmmword ptr [esp + 00h], xmm0
        movdqu xmmword ptr [esp + 10h], xmm1
        movdqu xmmword ptr [esp + 20h], xmm2
        movdqu xmmword ptr [esp + 30h], xmm3
        movdqu xmmword ptr [esp + 40h], xmm4
        movdqu xmmword ptr [esp + 50h], xmm5
        movdqu xmmword ptr [esp + 60h], xmm6
        movdqu xmmword ptr [esp + 70h], xmm7
        push ecx
        call bts_phys2002_clear_lt
        add esp, 4
        movdqu xmm7, xmmword ptr [esp + 70h]
        movdqu xmm6, xmmword ptr [esp + 60h]
        movdqu xmm5, xmmword ptr [esp + 50h]
        movdqu xmm4, xmmword ptr [esp + 40h]
        movdqu xmm3, xmmword ptr [esp + 30h]
        movdqu xmm2, xmmword ptr [esp + 20h]
        movdqu xmm1, xmmword ptr [esp + 10h]
        movdqu xmm0, xmmword ptr [esp + 00h]
        add esp, 80h
        pop edx
        pop ecx
        pop eax
        popfd
        sub esp, 64h
        push ebx
        push ebp
        push esi
        mov esi, ecx
        jmp dword ptr [g_cp_dtor_resume]
    }
}

struct code_patch {
    uint32_t rva;
    const unsigned char *original;
    size_t length;
    void *target;
    unsigned char opcode;   // E8 call, E9 jmp
    const char *label;
};
const code_patch kPatches[] = {
    {kBallRva, kBallOriginal, kBallPatchLength, reinterpret_cast<void *>(&ball_compare_thunk), 0xE8,
     "the ball-pair compare (RVA 0x164C1)"},
    {kCpRecalcExitRva, kCpRecalcExitOrig, sizeof(kCpRecalcExitOrig), reinterpret_cast<void *>(&cp_recalc_exit_thunk),
     0xE9, "recalc_friction_s_vals exit (RVA 0x1FFC1)"},
    {kCpCtorExitRva, kCpCtorExitOrig, sizeof(kCpCtorExitOrig), reinterpret_cast<void *>(&cp_ctor_exit_thunk), 0xE9,
     "IVP_Contact_Point ctor exit (RVA 0x1AA13)"},
    {kCpDtorEntryRva, kCpDtorEntryOrig, sizeof(kCpDtorEntryOrig), reinterpret_cast<void *>(&cp_dtor_entry_thunk), 0xE9,
     "IVP_Contact_Point dtor entry (RVA 0x1C230)"},
    {kConcaveReadRva, kConcaveReadOrig, sizeof(kConcaveReadOrig), code_of(&S_Behavior::GetLocalIntValue), 0xE8,
     "Physicalize's Concave Count read (RVA 0x28E1)"},
};

// Checks every site before the first write (the ball site's two bytes after the patch are checked, not written).
bool apply_patches(unsigned char *base, std::string &error) {
    for (const code_patch &p : kPatches)
        if (std::memcmp(base + p.rva, p.original, p.rva == kBallRva ? sizeof(kBallOriginal) : p.length)) {
            error = std::string("phys2002: unexpected code at ") + p.label;
            return false;
        }
    g_cp_dtor_resume = base + kCpDtorEntryRva + sizeof(kCpDtorEntryOrig);
    for (const code_patch &p : kPatches) {
        unsigned char *site = base + p.rva;
        unsigned char code[16];
        code[0] = p.opcode;
        const int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(p.target) - reinterpret_cast<intptr_t>(site + 5));
        std::memcpy(code + 1, &rel, 4);
        std::memset(code + 5, 0x90, p.length - 5);
        DWORD old = 0;
        if (!VirtualProtect(site, p.length, PAGE_EXECUTE_READWRITE, &old)) {
            error = std::string("phys2002: VirtualProtect failed at ") + p.label;
            return false;
        }
        std::memcpy(site, code, p.length);
        VirtualProtect(site, p.length, old, &old);
    }
    g_ball_hooked = true;
    return FlushInstructionCache(GetCurrentProcess(), nullptr, 0) != FALSE;
}
}  // namespace

namespace bts::phys2002 {
void select(const std::string &path) { g_path = path; }
bool requested() { return !g_path.empty(); }
bool loaded() { return g_module != nullptr; }
bool ball_hook_installed() { return g_ball_hooked; }

std::string sha256_file(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    std::vector<unsigned char> data;
    unsigned char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) data.insert(data.end(), buf, buf + n);
    std::fclose(f);
    unsigned char digest[32] = {};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, data.data(), static_cast<ULONG>(data.size()), digest, 32) != 0)
        return {};
    char hex[65];
    for (int i = 0; i < 32; ++i) std::snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    return hex;
}

bool lookup_contact_lt(const void *cp, float normal[3], double point[3]) {
    const size_t mask = g_contact_lt.size() - 1;
    for (size_t i = contact_lt_hash(cp, mask); g_contact_lt[i].cp != nullptr; i = (i + 1) & mask) {
        if (g_contact_lt[i].cp != cp) continue;
        const ContactLtSlot &s = g_contact_lt[i];
        if (!f32_bits_finite(s.normal_bits[0]) || !f32_bits_finite(s.normal_bits[1]) || !f32_bits_finite(s.normal_bits[2]) ||
            !f64_bits_finite(s.point_bits[1]) || !f64_bits_finite(s.point_bits[3]) || !f64_bits_finite(s.point_bits[5]) ||
            !((s.normal_bits[0] | s.normal_bits[1] | s.normal_bits[2]) & 0x7FFFFFFFu))
            return false;
        std::memcpy(normal, s.normal_bits, sizeof(s.normal_bits));
        std::memcpy(point, s.point_bits, sizeof(s.point_bits));
        return true;
    }
    return false;
}

bool load(plugin &out, std::string &error) {
    if (!g_module) {
        const std::string hash = sha256_file(g_path);
        if (hash != kSha256) {
            error = "phys2002: " + g_path + " has sha256 " + (hash.empty() ? "<unreadable>" : hash) + ", want " + kSha256;
            return false;
        }
        g_bts_phys2002_active = 1;
        // VxQuaternion::FromMatrix from the retail VxMath.dll next to it (Bin/, beside BuildingBlocks/)
        const size_t slash = g_path.find_last_of("/\\");
        const std::string vx = (slash == std::string::npos ? std::string(".") : g_path.substr(0, slash)) + "\\..\\Bin\\VxMath.dll";
        const std::string vx_hash = sha256_file(vx);
        if (vx_hash != kVxMathSha256) {
            error = "phys2002: " + vx + " has sha256 " + (vx_hash.empty() ? "<unreadable>" : vx_hash) + ", want " +
                    kVxMathSha256;
            return false;
        }
        HMODULE retail_vxmath = LoadLibraryExA(vx.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        void *from_matrix = retail_vxmath
            ? reinterpret_cast<void *>(GetProcAddress(retail_vxmath, "?FromMatrix@VxQuaternion@@QAEXABVVxMatrix@@HH@Z")) : nullptr;
        if (!from_matrix) {
            error = "phys2002: no retail VxQuaternion::FromMatrix in " + vx + " (error " + std::to_string(GetLastError()) + ")";
            return false;
        }
        HMODULE module = LoadLibraryExA(g_path.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
        if (!module) {
            error = "phys2002: LoadLibraryEx failed for " + g_path + " (error " + std::to_string(GetLastError()) + ")";
            return false;
        }
        auto *base = reinterpret_cast<unsigned char *>(module);
        auto *nt = reinterpret_cast<IMAGE_NT_HEADERS32 *>(base + reinterpret_cast<IMAGE_DOS_HEADER *>(base)->e_lfanew);
        const auto &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        const auto table = ck_table();
        int filled = 0;
        for (auto *imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(base + dir.VirtualAddress); imp->Name; ++imp) {
            const char *dll = reinterpret_cast<const char *>(base + imp->Name);
            const bool ck2 = _stricmp(dll, "CK2.dll") == 0, vxmath = _stricmp(dll, "VxMath.dll") == 0;
            HMODULE system = nullptr;
            if (!ck2 && !vxmath && !(system = LoadLibraryA(dll))) {
                error = std::string("phys2002: cannot load ") + dll;
                return false;
            }
            auto *names = reinterpret_cast<IMAGE_THUNK_DATA32 *>(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
            auto *slots = reinterpret_cast<IMAGE_THUNK_DATA32 *>(base + imp->FirstThunk);
            for (; names->u1.AddressOfData; ++names, ++slots) {
                if (IMAGE_SNAP_BY_ORDINAL32(names->u1.Ordinal)) {
                    error = std::string("phys2002: ordinal import from ") + dll;
                    return false;
                }
                const char *name = reinterpret_cast<const char *>(reinterpret_cast<IMAGE_IMPORT_BY_NAME *>(base + names->u1.AddressOfData)->Name);
                void *target = nullptr;
                if (ck2) {
                    auto it = table.find(name);
                    if (it != table.end()) target = it->second;
                } else if (vxmath) {
                    if (!std::strcmp(name, "?FromMatrix@VxQuaternion@@QAEXABVVxMatrix@@HH@Z")) target = from_matrix;
                    else if (!std::strcmp(name, "??4XString@@QAEAAV0@PBD@Z")) target = code_of(&S_XString::Assign);
                    else if (!std::strcmp(name, "??1XString@@QAE@XZ")) target = code_of(&S_XString::Destruct);
                } else {
                    target = reinterpret_cast<void *>(GetProcAddress(system, name));
                }
                if (!target) {
                    error = std::string("phys2002: unresolved import ") + dll + "!" + name;
                    return false;
                }
                DWORD old = 0;
                VirtualProtect(&slots->u1.Function, sizeof(DWORD), PAGE_READWRITE, &old);
                slots->u1.Function = static_cast<DWORD>(reinterpret_cast<uintptr_t>(target));
                VirtualProtect(&slots->u1.Function, sizeof(DWORD), old, &old);
                ++filled;
            }
        }
        if (!apply_patches(base, error)) return false;
        using dll_main = BOOL(WINAPI *)(HINSTANCE, DWORD, LPVOID);
        if (!reinterpret_cast<dll_main>(base + nt->OptionalHeader.AddressOfEntryPoint)(module, DLL_PROCESS_ATTACH, nullptr)) {
            error = "phys2002: DllMain failed";
            return false;
        }
        g_module = module;
        std::fprintf(stderr, "phys2002: %s (sha256 %.16s) mapped at %p, %d imports filled, FromMatrix from %s, "
                     "ball-pair compare keyed by CK id, contact observers on\n", g_path.c_str(), hash.c_str(),
                     static_cast<void *>(base), filled, vx.c_str());
    }
    out.count = reinterpret_cast<int (*)()>(GetProcAddress(g_module, "CKGetPluginInfoCount"));
    out.info = reinterpret_cast<CKPluginInfo *(*)(int)>(GetProcAddress(g_module, "CKGetPluginInfo"));
    out.declarations = reinterpret_cast<void (*)(XObjectDeclarationArray *)>(GetProcAddress(g_module, "RegisterBehaviorDeclarations"));
    if (!out.count || !out.info || !out.declarations) {
        error = "phys2002: plugin exports missing";
        return false;
    }
    return true;
}

unsigned char *manager(CKContext *context) {
    return context ? reinterpret_cast<unsigned char *>(context->GetManagerByGuid(kPhysicsManagerGuid)) : nullptr;
}

unsigned char *environment(CKContext *context) {
    unsigned char *m = manager(context);
    return m ? *reinterpret_cast<unsigned char **>(m + ivp2002::MGR_ENV) : nullptr;
}

namespace {
bool safe_read(const void *p, void *out, size_t n) noexcept {   // Ballrain's SafeRead: SEH + memcpy
    if (!p) return false;
    __try {
        std::memcpy(out, p, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <class T> bool rd(const void *base, ptrdiff_t offset, T &out) {
    return base && safe_read(static_cast<const unsigned char *>(base) + offset, &out, sizeof(T));
}

// The ball's object: among the awake movable objects (the manager's vector, Ballrain's FindBallReal2002), else among
// all objects of the root cluster (a ball being placed, sleeping or frozen in a trafo is not in the vector). The walk
// is Ballrain's WalkCluster2002 started from the environment's static_object, which lives as long as the environment.
// No cache (Ballrain's agent keeps one and drops it from its Physicalize hook; the host has none): a freed object can
// still hold client_data == ball for some frames, while the vector and the cluster list hold live objects only.
const unsigned char *find_ball(CKContext *context, const void *ball) {
    using namespace ivp2002;
    const unsigned char *mgr = manager(context), *env = environment(context), *anchor = nullptr;
    uint16_t memsize = 0, n = 0;
    void **elems = nullptr;
    if (!ball || !rd(mgr, MGR_MOVABLE_VEC, memsize) || !rd(mgr, MGR_MOVABLE_VEC + 2, n) ||
        !rd(mgr, MGR_MOVABLE_VEC + 4, elems) || !elems || n > memsize || !rd(env, ENV_STATIC_OBJECT, anchor))
        return nullptr;
    auto is_ball = [&](const unsigned char *ro) {
        void *client = nullptr;
        return rd(ro, RO_CLIENT, client) && client == ball;
    };
    for (int i = 0; i < n; ++i) {
        const unsigned char *ro = nullptr;
        if (safe_read(elems + i, &ro, sizeof(ro)) && is_ball(ro)) return ro;
    }
    for (ptrdiff_t link : {RO_NEXT, RO_PREV}) {   // next_in_cluster, then prev_in_cluster; cluster nodes skipped
        const unsigned char *o = nullptr;
        rd(anchor, link, o);
        for (int guard = 0; o && o != anchor && guard < 20000; ++guard) {
            int32_t type = 0;
            if (!rd(o, RO_TYPE, type)) break;
            if (type != TYPE_CLUSTER && is_ball(o)) return o;
            if (!rd(o, link, o)) break;
        }
    }
    return nullptr;
}
}  // namespace

bool read_clock(CKContext *context, double &now, double &last_psi) {
    const unsigned char *env = environment(context);
    return rd(env, ivp2002::ENV_CURRENT_TIME, now) && rd(env, ivp2002::ENV_LAST_PSI, last_psi);
}

bool read_ball(CKContext *context, const void *ball, ball_core &out) {
    using namespace ivp2002;
    const unsigned char *ro = find_ball(context, ball), *core = nullptr;
    out.real = ro;
    return ro && rd(ro, RO_CORE, core) && core && rd(core, CO_POS, out.pos) && rd(core, CO_QL, out.quat) &&
           rd(core, CO_S, out.speed) && rd(core, CO_RS, out.rot_speed);
}

unsigned read_contacts(const unsigned char *real, contact *out, unsigned max) {
    using namespace ivp2002;
    unsigned total = 0;
    unsigned char *head = nullptr;
    rd(real, RO_FRIC, head);
    for (unsigned char *s = head; s && total < 255;) {
        if (total < max) {
            contact &c = out[total];
            c = contact{};
            int16_t offset = 0;
            rd(s, SF_CPOFF, offset);
            unsigned char *cp = s + offset;
            unsigned char *other = s == cp + CP_SYN0 ? cp + CP_SYN1 : s == cp + CP_SYN1 ? cp + CP_SYN0 : nullptr;
            const unsigned char *object = nullptr;
            if (other && rd(other, SF_LOBJ, object)) rd(object, RO_CLIENT, c.partner);
            rd(cp, CP_PRESSURE, c.pressure);
            rd(cp, CP_GAP, c.gap);
            c.normal_known = lookup_contact_lt(cp, c.normal, c.point);
        }
        ++total;
        unsigned char *next = nullptr;
        if (!rd(s, SF_NEXT, next) || next == s || next == head) break;
        s = next;
    }
    return total;
}

bool reset_clock(CKContext *context, float smoothed_delta, int movement_check, unsigned seed, std::string &error) {
    unsigned char *mgr = manager(context);
    unsigned char *env = environment(context);
    if (!g_module || !mgr || !env) {
        error = "phys2002: no manager / environment";
        return false;
    }
    using namespace ivp2002;
    *reinterpret_cast<double *>(*reinterpret_cast<unsigned char **>(env + ENV_TIME_MANAGER) + TM_BASE_TIME) = 0;
    *reinterpret_cast<double *>(env + ENV_CURRENT_TIME) = 0;
    *reinterpret_cast<double *>(env + ENV_LAST_PSI) = 0;
    *reinterpret_cast<double *>(env + ENV_NEXT_PSI) = 1.0 / 66;
    if (movement_check >= 0) *reinterpret_cast<short *>(env + ENV_NEXT_MOVEMENT_CHECK) = static_cast<short>(movement_check);
    *reinterpret_cast<unsigned *>(reinterpret_cast<unsigned char *>(g_module) + RVA_RAND_SEED) = seed;
    *reinterpret_cast<float *>(mgr + MGR_DELTA) = smoothed_delta;
    return true;
}
}  // namespace bts::phys2002
