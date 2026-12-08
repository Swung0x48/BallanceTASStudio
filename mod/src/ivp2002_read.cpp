// The 2002 DLL's clock in the retail game (ivp2002_read.hpp).
//
// Ported from engine/host/x86p2002/phys2002.cpp (Studio commit 3542403): manager, environment, safe_read, rd and
// read_clock as they are; reset_clock without the movement-check and seed writes (retail keeps the cold process's
// values, docs/retail-design.md 2 "Clock reset"), which is BallrainIO's ResetPhysicsTime (Ballrain BallrainIO/src/
// BallrainIO.cpp at commit 62cc8b1).
#include "ivp2002_read.hpp"
#include "ivp2002.h"

#include "CKAll.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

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

}  // namespace btsio::ivp2002_read
