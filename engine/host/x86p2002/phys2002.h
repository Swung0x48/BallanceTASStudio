#pragma once
// Ballance TAS Studio x86p2002: the ORIGINAL 2002 physics_RT.dll inside the 32-bit engine (docs/engine.md section 8).
// Ported from Ballrain headless/src/phys2002.hpp and phys2002.cpp at commit fc40c8e (patch 0003-hlwin-phys2002).
//
// The DLL file is never modified: after its sha256 is checked it is mapped with LoadLibraryEx(DONT_RESOLVE_DLL_REFERENCES)
// and its import table is filled by hand: CK2.dll / VxMath.dll names resolve to thiscall shims over the statically
// linked Ballanced CK2 / VxMath (the retail decorated names differ only in char * against const char * and long
// against int: the same x86 ABI), VxQuaternion::FromMatrix to the retail Bin/VxMath.dll's own export, MSVCRT and
// KERNEL32 to the system DLLs (as in Player.exe). Then its DllMain runs and its plugin exports are registered as the
// "physics_RT" static plugin in place of the source physics (engine/patches/x86p2002).
//
// Changes to the mapped image (never to the file; the original bytes are checked before any write):
//   1. The ball-pair order compare (IVP_Mindist_Manager, RVA 0x164C1: `client_data0 < client_data1`, two CK3dEntity
//      heap addresses) calls a key function instead, the CK id, as the source build's bmmo_ball_order_key does.
//   2. Read-only observers at the exit of IVP_Contact_Point::recalc_friction_s_vals (RVA 0x1FFC1), the exit of the
//      contact point's constructor (0x1AA13) and the entry of its destructor (0x1C230): the 2002 contact point has no
//      surf_normal_ws / last_contact_point_ws, and its tmp_contact_info lives in memory freed after the PSI, so the
//      world normal and contact point are copied while they are live.
//   3. Physicalize's read of its local 2 into an int (RVA 0x28E1) copies at most 4 bytes: in the legacy three-local
//      instance that local is a 12-byte vector, and the full copy overwrites the caller's saved register
//      (docs/engine.md 8.5).

#include <string>

class CKPluginInfo;
class CKObjectDeclaration;
template <class T> class XArray;
typedef XArray<CKObjectDeclaration *> XObjectDeclarationArray;
class CKContext;

namespace bts::phys2002 {
constexpr const char *kSha256 = "e72e4afcfa5c33a7d3d27776137f8c997b3c52d89d8a8a4745f1ca21e45893ec";
// The retail VxMath.dll (Bin/) whose VxQuaternion::FromMatrix the DLL is given; checked like the DLL before it is
// loaded (its DllMain runs). The hash of the retail game's file; assumption: every retail copy has this one.
constexpr const char *kVxMathSha256 = "bd17dddb747c943e6e090471305aeda7f87cfbca401b3fada36be400285973a2";

struct plugin {
    int (*count)() = nullptr;
    CKPluginInfo *(*info)(int) = nullptr;
    void (*declarations)(XObjectDeclarationArray *) = nullptr;
};

// The DLL to load (absolute path), before the engine is created; "" (the default) keeps the source physics.
void select(const std::string &path);
bool requested();
// Lower-case hex sha256 of a file, "" when it cannot be read.
std::string sha256_file(const std::string &path);

// Loads the selected DLL once per process; fails on a wrong hash, an unresolved import, unexpected code at a hook
// site or DllMain. The process is not usable for the 2002 physics afterwards if it fails.
bool load(plugin &out, std::string &error);
bool loaded();
bool ball_hook_installed();

// The world normal and contact point of a contact point, as the observer last copied them.
bool lookup_contact_lt(const void *cp, float normal[3], double point[3]);

// Raw state of the 2002 DLL (ivp2002.h).
unsigned char *manager(CKContext *context);       // the DLL's CKIpionManager (TT_PHYSICS_MANAGER_GUID)
unsigned char *environment(CKContext *context);   // its IVP_Environment

// Reads of the DLL's memory for the trace record (as Ballrain's agent reads them, ballrain_agent.cpp at fc40c8e).
// Every read is SEH-guarded: nothing is called inside the DLL and nothing is written.
struct ball_core {
    const unsigned char *real = nullptr;   // the ball's IVP_Real_Object
    double pos[3] = {}, quat[4] = {};      // pos_world_f_core_last_psi, q_world_f_core_last_psi (x y z w)
    float speed[3] = {}, rot_speed[3] = {};
};
struct contact {
    void *partner = nullptr;   // the other object's client_data (its CK3dEntity)
    float normal[3] = {};      // the observer's copy; zero when it has none (normal_known false)
    double point[3] = {};
    bool normal_known = false;
    float pressure = 0, gap = 0;
};
// The IVP clock: current_time and time_of_last_psi.
bool read_clock(CKContext *context, double &now, double &last_psi);
// The ball's real object (client_data == ball): among the manager's awake movable objects, else among the root
// cluster's objects (phys2002.cpp find_ball). False when it has none.
bool read_ball(CKContext *context, const void *ball, ball_core &out);
// The ball's friction contacts, the first `max` stored; returns how many there are (at most 255).
unsigned read_contacts(const unsigned char *real, contact *out, unsigned max);

// TASSupport OnStart's clock reset on the DLL's memory (BallrainIO ResetPhysicsTime), plus the state Player.exe has
// at that point: next_movement_check (< 0 keeps it) and the IVP random seed.
bool reset_clock(CKContext *context, float smoothed_delta, int movement_check, unsigned seed, std::string &error);
}  // namespace bts::phys2002
