#pragma once
// Reads (and the one clock write) of the 2002 physics_RT.dll's memory in the retail game. Offsets: ivp2002.h, included
// in place from engine/host/x86p2002/ (valid for the file with sha256 kPhys2002Sha256 only; the mod refuses any other).
// The clock and the cold values (start-up), the ball's core and its friction contacts (every record).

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

// The ball's IVP core (phys2002.h ball_core).
struct ball_core {
    const unsigned char *real = nullptr;   // the ball's IVP_Real_Object
    double pos[3] = {}, quat[4] = {};      // pos_world_f_core_last_psi, q_world_f_core_last_psi (x y z w)
    float speed[3] = {}, rot_speed[3] = {};
};
// One friction contact (phys2002.h contact without the observers' normal and point: retail has no observers).
struct contact {
    void *partner = nullptr;   // the other object's client_data (its CK3dEntity), not checked
    float pressure = 0, gap = 0;
};
// The ball's real object (client_data == ball) among the manager's awake movable objects, else among the root
// cluster's objects. False when it has none.
bool read_ball(CKContext *context, const void *ball, ball_core &out);
// The friction contacts of a real object: all of them counted (at most 255), the first `max` stored.
unsigned read_contacts(const unsigned char *real, contact *out, unsigned max);

}  // namespace btsio::ivp2002_read
