#pragma once
// Reads (and the one clock write) of the 2002 physics_RT.dll's memory in the retail game. Offsets: ivp2002.h, included
// in place from engine/host/x86p2002/ (valid for the file with sha256 kPhys2002Sha256 only; the mod refuses any other).
// S1 has the clock part; S5 adds the ball, its contacts and the PSI counts.

class CKContext;

namespace btsio::ivp2002_read {

constexpr const char *kPhys2002Sha256 = "e72e4afcfa5c33a7d3d27776137f8c997b3c52d89d8a8a4745f1ca21e45893ec";

unsigned char *manager(CKContext *context);       // the DLL's CKIpionManager (TT_PHYSICS_MANAGER_GUID)
unsigned char *environment(CKContext *context);   // its IVP_Environment
unsigned char *module_base();                     // the loaded physics_RT.dll

// current_time and time_of_last_psi.
bool read_clock(CKContext *context, double &now, double &last_psi);
// next_movement_check and IVP_RAND_SEED, the two values a cold process holds (4 and 3560118427) that the reset
// leaves alone in retail.
bool read_cold_values(CKContext *context, unsigned &movement_check, unsigned &rand_seed);
// TASSupport's and BallrainIO's ResetPhysicsTime: base time, current time, last PSI 0, next PSI 1/66, the manager's
// smoothed delta. Nothing else.
bool reset_clock(CKContext *context, float smoothed_delta);

}  // namespace btsio::ivp2002_read
