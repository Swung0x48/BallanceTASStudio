#pragma once
// The trace record's state fields, the HS readout, the image patch and the foreground hand-back: small functions and
// objects the player calls (docs/retail-design.md 3.1, 5.3, 5.4).

#include "bts_proto.h"

#include "CKAll.h"

#include <cstdint>
#include <string>

namespace btsio {

class Lookup;

// record_basic.cpp: the fields the 11.2 gate reads, at F5 of frame `frame` (Host::fill's state part: frame, delta,
// keys, game time, the ball's flag, type and matrix, sector, points, lives, life bonus). The SR, the event flags and
// the hash are added at F1 of the next frame (Events::finish).
void fill_basic(Lookup &lookup, int64_t frame, const bts_input_frame &in, double game_time, bts_trace_record &r);

// The objects below keep their state in fixed members and never allocate: they run in every frame inside the game,
// whose heap order is part of retail's outcome (the ball-pair order follows CK3dEntity addresses, docs/retail-design.md
// 18), so the mod's per-frame work must not move the game's later allocations.

// record_ivp.cpp: the rest of Host::fill at F5: the IVP clock and the PSI counts, the camera, and with a ball that has
// a physics object its IVP core and friction contacts (BTS_TF_IVP, BTS_TF_AIRBORNE). The contact normal and point stay
// zero (the retail game has no contact observers) and a contact's `other` is 0xFFFFFFFF (retail sends no level blob).
class IvpFields {
public:
    // Frame 0's time hook, before frame 0's tick: the PSI count the first record's psis_this_frame counts from (the
    // host reads it at the end of its load).
    void baseline(CKContext *context);
    // After frame 0's record, when the physics clock was reset: PSIs count from 0 (Host::play at reset_frame).
    void clock_was_reset() {
        psi_before_ = 0;
        clock_reset_ = true;
    }
    void fill(Lookup &lookup, bts_trace_record &r);

private:
    bool read_ball(CKContext *context, CK3dEntity *ball, bts_trace_record &r);
    uint8_t contact_kind(CKContext *context, CK3dEntity *e);
    CKObject *cached(CKContext *context, CK_ID &id, const char *name, CK_CLASSID cid);

    int64_t psi_before_ = 0;
    bool clock_reset_ = false;
    CK_ID cam_id_ = 0, cam_ref_id_ = 0, floors_id_ = 0, rails_id_ = 0, stoppers_id_ = 0;
};

// hs.cpp: small score balls in flight (Ballrain's Agent::CountFollowers, as the host's Host::followers counts them):
// the visible small balls (P_Extra_Point_Ball1..6) of every score ball instance whose touched ball
// (P_Extra_Point_Ball0) is hidden. The record's `followers` every frame, and the HS readout at the end.
class Followers {
public:
    uint8_t count(CKContext *context);

private:
    static constexpr int kMaxInstances = 256;   // a level has a few dozen score balls
    struct ScoreBall {
        int instance;          // nnn, or -1 for the template
        CK_ID ball[7];         // 0 where the object is missing
        char name[7][32];      // the names the objects had (an id is reused once its object is gone)
    };
    void find(CKContext *context);
    ScoreBall score_balls_[kMaxInstances] = {};
    int found_ = 0;
    int entities_ = -1;   // the 3D entity count they were found at
};

// hs.cpp: the game's HS as its end screen computes it (Ballrain docs/benchmarks.md "HS readout"): Points + 20 x
// followers + Lifes x LifeBonus + LevelBonus, read at the end of a run. -1 for what cannot be read.
struct HsReadout {
    int32_t points = -1, lives = -1, life_bonus = -1, level_bonus = -1, followers = -1, hs = -1;
};
HsReadout read_hs(Lookup &lookup, Followers &followers, int level);

// phys_patch.cpp: the bounded read at RVA 0x28E1 of the loaded physics_RT.dll.
bool apply_bound_read(unsigned char *physics_base, std::string &error);

// focus.cpp: hands the foreground back when this process holds it with a hidden window; the log line, or "".
std::string return_foreground();

}  // namespace btsio
