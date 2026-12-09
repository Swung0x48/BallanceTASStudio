// A retail trace against a headless trace of the same record (docs/retail-design.md 7 and 8.3). Pure: it reads the two
// traces and nothing else. The ball subset is judged bitwise: the BALL flag and the 12 floats of ball_matrix frame by
// frame, the LevelFinish frame, the SR at LevelFinish and the final SR. The secondary groups are reported only, each
// where both records mark it valid. Not compared, as the design lists them: the camera, the contacts' normal, point
// and partner index, ball_name, the small balls in flight (an older engine writes 0), frame 0's ivp_time and
// psis_this_frame (the clock before the reset) and anything rand() drives.
#include "retail.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bts {
namespace {

// n of the LevelFinish frame: the run's own value, else the first current LEVEL_FINISH event's frame + 1 (a trace made
// from records has events but no run end; compare.cpp finds the finish the same way).
int64_t finish_of(const bts_trace& t) {
    if (t.finish_frame >= 0) return t.finish_frame;
    for (int64_t i = 0; i < t.event_count(); ++i) {
        bool stale = false;
        const auto& e = t.event_at(i, &stale);
        if (!stale && e.ev.kind == BTS_EV_LEVEL_FINISH) return e.ev.frame + 1;
    }
    return -1;
}

template <class T>
bool same(const T& a, const T& b) {
    return std::memcmp(&a, &b, sizeof a) == 0;  // bits: -0 is not 0, a NaN equals the same NaN
}

// The flags both kinds of run fill from the game's own state; IVP and CAMERA say what the record holds (AIRBORNE is
// compared with the contacts).
constexpr uint16_t kStateFlags = BTS_TF_INGAME | BTS_TF_PAUSED | BTS_TF_FINISHED | BTS_TF_SR_RUNNING;

// The first secondary field that differs, in the order reported; nullptr if none.
const char* other_difference(const bts_trace_record& a, const bts_trace_record& b) {
    if (!same(a.delta_ms, b.delta_ms)) return "delta_ms";
    if (!same(a.keys, b.keys)) return "keys";
    if (!same(a.game_time_ms, b.game_time_ms)) return "game_time_ms";
    if ((a.flags & BTS_TF_BALL) && (b.flags & BTS_TF_BALL) && a.ball_type != b.ball_type) return "ball_type";
    if (a.sector != b.sector) return "sector";
    if (a.points != b.points) return "points";
    if (a.lives != b.lives) return "lives";
    if (a.life_bonus != b.life_bonus) return "life_bonus";
    if (!same(a.sr_ms, b.sr_ms)) return "sr_ms";
    if ((a.flags & kStateFlags) != (b.flags & kStateFlags)) return "flags";
    if (!(a.flags & BTS_TF_IVP) || !(b.flags & BTS_TF_IVP)) return nullptr;
    if (a.frame > 0 && !same(a.ivp_time, b.ivp_time)) return "ivp_time";
    if (a.psi_count != b.psi_count) return "psi_count";
    if (a.frame > 0 && a.psis_this_frame != b.psis_this_frame) return "psis_this_frame";   // frame 0: the clock's phase
    if (!same(a.ivp_pos, b.ivp_pos)) return "ivp_pos";
    if (!same(a.ivp_quat, b.ivp_quat)) return "ivp_quat";
    if (!same(a.velocity, b.velocity)) return "velocity";
    if (!same(a.angular_velocity, b.angular_velocity)) return "angular_velocity";
    // The ball's friction contacts, as both read them from the 2002 DLL: not their normal and point (the retail game
    // has no contact observers) nor the partner's name index (retail sends no level blob).
    if ((a.flags & BTS_TF_AIRBORNE) != (b.flags & BTS_TF_AIRBORNE)) return "airborne";
    if (a.contact_total != b.contact_total) return "contact_total";
    if (a.contact_count != b.contact_count) return "contact_count";
    for (int k = 0; k < a.contact_count && k < BTS_TRACE_CONTACTS; ++k) {
        if (a.contacts[k].kind != b.contacts[k].kind) return "contact_kind";
        if (!same(a.contacts[k].pressure, b.contacts[k].pressure)) return "contact_pressure";
        if (!same(a.contacts[k].gap, b.contacts[k].gap)) return "contact_gap";
    }
    return nullptr;
}

}  // namespace

void verify_retail_traces(const bts_trace* retail, const bts_trace* headless, bts_retail_verify* out) {
    if (out->struct_size < sizeof(uint32_t)) fail(BTS_E_ARG, "out struct_size is not set");
    const bts_trace& r = *retail;
    const bts_trace& h = *headless;
    bts_retail_verify v{};
    v.struct_size = sizeof v;
    v.first_ball_difference = -1;
    v.first_other_difference = -1;
    v.other_field = "";
    v.frames_compared = std::min(r.valid, h.valid);
    bts_trace_record a, b;
    for (int64_t i = 0; i < v.frames_compared; ++i) {
        r.get(i, &a);
        h.get(i, &b);
        const bool ball_a = a.flags & BTS_TF_BALL, ball_b = b.flags & BTS_TF_BALL;
        if (v.first_ball_difference < 0 && (ball_a != ball_b || (ball_a && !same(a.ball_matrix, b.ball_matrix))))
            v.first_ball_difference = i + 1;
        if (ball_a && ball_b) {
            double d2 = 0;
            for (int k = 9; k < 12; ++k) d2 += (double(a.ball_matrix[k]) - double(b.ball_matrix[k])) *
                                               (double(a.ball_matrix[k]) - double(b.ball_matrix[k]));
            v.max_position_error = std::max(v.max_position_error, std::sqrt(d2));
        }
        const char* other = v.first_other_difference < 0 ? other_difference(a, b) : nullptr;
        if (other) v.first_other_difference = i + 1, v.other_field = other;
    }
    // A frame one run played and the other did not differs too (it has a ball on one side only, or no record).
    if (v.first_ball_difference < 0 && r.valid != h.valid) v.first_ball_difference = v.frames_compared + 1;

    const int64_t fr = finish_of(r), fh = finish_of(h);
    v.finish_equal = fr == fh;
    // The SR at LevelFinish is the LevelFinish frame's record (the mod writes it as the engines do).
    auto sr_at_finish = [](const bts_trace& t, int64_t f, double* sr) {
        if (f < 1 || f > t.valid) return false;
        bts_trace_record rec;
        t.get(f - 1, &rec);
        *sr = rec.sr_ms;
        return true;
    };
    double sa = 0, sb = 0;
    const bool ha = sr_at_finish(r, fr, &sa), hb = sr_at_finish(h, fh, &sb);
    v.sr_equal = same(r.sr_ms, h.sr_ms) && ha == hb && (!ha || same(sa, sb));
    v.hash_equal = r.trace_hash == h.trace_hash;

    uint32_t size = std::min<uint32_t>(out->struct_size, sizeof v);
    std::memcpy(out, &v, size);
    out->struct_size = size;
}

}  // namespace bts
