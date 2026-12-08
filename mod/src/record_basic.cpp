// The record fields the 11.2 gate reads (record.hpp). Ported from engine/host/studio_host.cpp Host::fill and
// put_matrix (Studio commit 3542403); the IVP, camera and contact fields come with S5.
#include "events.hpp"
#include "record.hpp"

#include <cstring>

namespace btsio {
namespace {
uint8_t ball_type_of(const char *name) {
    if (!name) return BTS_BALL_OTHER;
    if (!std::strcmp(name, "Ball_Wood")) return BTS_BALL_WOOD;
    if (!std::strcmp(name, "Ball_Stone")) return BTS_BALL_STONE;
    if (!std::strcmp(name, "Ball_Paper")) return BTS_BALL_PAPER;
    return BTS_BALL_OTHER;
}

void put_matrix(float out[12], const VxMatrix &m) {
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) out[r * 3 + c] = m[r][c];
}
}  // namespace

void fill_basic(Lookup &lookup, int64_t frame, const bts_input_frame &in, double game_time, bts_trace_record &r) {
    r = bts_trace_record{};
    r.frame = frame;
    r.delta_ms = in.delta_ms;
    r.keys = in.keys;
    r.game_time_ms = game_time;
    r.sr_ms = -1;
    r.sector = lookup.cell("IngameParameter", 0, 1);
    r.points = lookup.cell("Energy", 0, 0);
    r.lives = lookup.cell("Energy", 0, 1);
    r.life_bonus = lookup.cell("Energy", 0, 5);
    r.ball_name = 0xFFFFFFFFu;   // retail sends no level blob (docs/retail-design.md 4.2)
    if (CK3dEntity *ball = lookup.current_ball()) {
        r.flags |= BTS_TF_BALL;
        r.ball_type = ball_type_of(ball->GetName());
        put_matrix(r.ball_matrix, ball->GetWorldMatrix());
        if (fill_ivp(lookup.context(), r)) r.flags |= BTS_TF_IVP;
    }
}

}  // namespace btsio
