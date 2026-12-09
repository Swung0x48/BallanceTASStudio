// The 2002 DLL's memory in the retail game (ivp2002_read.hpp).
//
// Ported from engine/host/x86p2002/phys2002.cpp (Studio commit 3542403): manager, environment, safe_read, rd,
// read_clock, find_ball and read_ball as they are; read_contacts without the observers' normal and point (the
// retail game has no observers, docs/retail-design.md 2 "Image patches"); reset_clock without the movement-check and
// seed writes (retail keeps the cold process's values, docs/retail-design.md 2 "Clock reset"), which is BallrainIO's
// ResetPhysicsTime (Ballrain BallrainIO/src/BallrainIO.cpp at commit 62cc8b1).
#include "ivp2002_read.hpp"
#include "ivp2002.h"

#include "CKAll.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace btsio::ivp2002_read {
namespace {
const CKGUID kPhysicsManagerGuid(0x6BED328B, 0x141F5148);   // TT_PHYSICS_MANAGER_GUID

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
}  // namespace

unsigned char *manager(CKContext *context) {
    return context ? reinterpret_cast<unsigned char *>(context->GetManagerByGuid(kPhysicsManagerGuid)) : nullptr;
}

unsigned char *environment(CKContext *context) {
    unsigned char *m = manager(context);
    unsigned char *env = nullptr;
    return rd(m, ivp2002::MGR_ENV, env) ? env : nullptr;
}

namespace {
// The ball's object: among the awake movable objects (the manager's vector, Ballrain's FindBallReal2002), else among
// all objects of the root cluster (a ball being placed, sleeping or frozen in a trafo is not in the vector), walked
// from the environment's static_object. No cache: a freed object can still hold client_data == ball for some frames,
// while the vector and the cluster list hold live objects only.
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

unsigned char *module_base() { return reinterpret_cast<unsigned char *>(GetModuleHandleA("physics_RT.dll")); }

bool read_clock(CKContext *context, double &now, double &last_psi) {
    const unsigned char *env = environment(context);
    return rd(env, ivp2002::ENV_CURRENT_TIME, now) && rd(env, ivp2002::ENV_LAST_PSI, last_psi);
}

bool read_cold_values(CKContext *context, unsigned &movement_check, unsigned &rand_seed) {
    int16_t check = 0;
    const bool ok = rd(environment(context), ivp2002::ENV_NEXT_MOVEMENT_CHECK, check) &&
                    rd(module_base(), ivp2002::RVA_RAND_SEED, rand_seed);
    movement_check = static_cast<unsigned>(static_cast<uint16_t>(check));
    return ok;
}

bool reset_clock(CKContext *context, float smoothed_delta) {
    unsigned char *mgr = manager(context);
    unsigned char *env = environment(context);
    unsigned char *time_manager = nullptr;
    if (!mgr || !env || !rd(env, ivp2002::ENV_TIME_MANAGER, time_manager) || !time_manager) return false;
    using namespace ivp2002;
    *reinterpret_cast<double *>(time_manager + TM_BASE_TIME) = 0;
    *reinterpret_cast<double *>(env + ENV_CURRENT_TIME) = 0;
    *reinterpret_cast<double *>(env + ENV_LAST_PSI) = 0;
    *reinterpret_cast<double *>(env + ENV_NEXT_PSI) = 1.0 / 66;
    *reinterpret_cast<float *>(mgr + MGR_DELTA) = smoothed_delta;
    return true;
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
        }
        ++total;
        unsigned char *next = nullptr;
        if (!rd(s, SF_NEXT, next) || next == s || next == head) break;
        s = next;
    }
    return total;
}

}  // namespace btsio::ivp2002_read
