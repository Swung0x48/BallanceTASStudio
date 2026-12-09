// bts_retail_verify_traces on synthetic traces (docs/retail-design.md 8.3): the ball subset is judged bitwise (BALL
// flag, ball_matrix, LevelFinish, the SR at LevelFinish), the secondary groups are reported where both records hold
// them, and the fields the design leaves out (camera, the contacts' normal, point and partner, frame 0's clock) are not
// compared.
#include "common.hpp"

#include <cmath>
#include <cstring>
#include <functional>
#include <memory>

namespace {

// A run of n frames: the ball rolls along x, the SR runs from frame 10, LevelFinish at frame index finish (n = finish + 1).
std::vector<bts_trace_record> run(int64_t n, int64_t finish = -1) {
    std::vector<bts_trace_record> out(static_cast<size_t>(n));
    for (int64_t i = 0; i < n; ++i) {
        bts_trace_record& r = out[size_t(i)];
        r.frame = i;
        r.delta_ms = 1000.0f / 264;
        r.keys = BTS_KEY_UP;
        r.game_time_ms = double(i + 1) * r.delta_ms;
        r.sr_ms = i < 10 ? -1 : double(i - 9) * r.delta_ms;
        r.flags = BTS_TF_BALL | BTS_TF_INGAME | (i >= 10 ? BTS_TF_SR_RUNNING : 0);
        if (finish >= 0 && i >= finish) r.flags |= BTS_TF_FINISHED;
        r.ball_type = BTS_BALL_WOOD;
        r.sector = 1 + int32_t(i / 50);
        r.points = 1000 - int32_t(i / 10);
        r.lives = 3;
        r.life_bonus = 200;
        r.ball_matrix[0] = r.ball_matrix[4] = r.ball_matrix[8] = 1;
        r.ball_matrix[9] = 0.25f * float(i);
        r.ball_matrix[10] = 2;
        r.ball_matrix[11] = -3;
        r.camera_pos[0] = 1;
        r.camera_yaw = 0.5f;
    }
    return out;
}

using Trace = std::unique_ptr<bts_trace, void (*)(bts_trace*)>;

Trace make(const std::vector<bts_trace_record>& recs, int64_t finish_index = -1) {
    bts_trace* t = nullptr;
    REQUIRE_OK(bts_trace_create(1, recs.data(), int64_t(recs.size()), nullptr, &t));
    if (finish_index >= 0) REQUIRE_OK(bts_trace_add_event(t, BTS_EV_LEVEL_FINISH, finish_index, 0, 0, nullptr));
    return Trace(t, bts_trace_free);
}

bts_retail_verify verify(const Trace& retail, const Trace& headless) {
    bts_retail_verify v{sizeof v};
    REQUIRE_OK(bts_retail_verify_traces(retail.get(), headless.get(), &v));
    return v;
}

// The verify of a copy of the run changed by `edit`, against the run itself.
bts_retail_verify changed(const std::function<void(std::vector<bts_trace_record>&)>& edit, int64_t n = 200,
                          int64_t finish = 150) {
    auto h = run(n, finish), r = h;
    edit(r);
    return verify(make(r, finish), make(h, finish));
}

float next_up(float f) { return std::nextafter(f, INFINITY); }

}  // namespace

TEST_CASE("retail verify: equal runs") {
    auto recs = run(200, 150);
    bts_retail_verify v = verify(make(recs, 150), make(recs, 150));
    CHECK(v.struct_size == sizeof v);
    CHECK(v.frames_compared == 200);
    CHECK(v.first_ball_difference == -1);
    CHECK(v.max_position_error == 0);
    CHECK(v.finish_equal == 1);
    CHECK(v.sr_equal == 1);
    CHECK(v.hash_equal == 1);
    CHECK(v.first_other_difference == -1);
    CHECK(std::string(v.other_field).empty());
}

TEST_CASE("retail verify: one ulp of the ball's position at frame index 120 is a ball difference at n 121") {
    bts_retail_verify v = changed([](auto& r) {
        for (size_t i = 120; i < r.size(); ++i) r[i].ball_matrix[9] = next_up(r[i].ball_matrix[9]);
    });
    CHECK(v.first_ball_difference == 121);
    CHECK(v.max_position_error > 0);
    CHECK(v.max_position_error < 1e-4);
    CHECK(v.first_other_difference == -1);  // the matrix is the ball subset, not a secondary field
    CHECK(v.finish_equal == 1);

    // A rotation bit counts as much as a position bit; -0 is not 0.
    v = changed([](auto& r) { r[7].ball_matrix[1] = -0.0f; });
    CHECK(v.first_ball_difference == 8);
    CHECK(v.max_position_error == 0);
}

TEST_CASE("retail verify: a frame with the ball on one side only, and a frame only one run played") {
    bts_retail_verify v = changed([](auto& r) { r[30].flags &= uint16_t(~BTS_TF_BALL); });
    CHECK(v.first_ball_difference == 31);
    // Without a ball the matrix is not compared.
    auto h = run(100);
    auto r = h;
    h[5].flags = r[5].flags = BTS_TF_INGAME;
    r[5].ball_matrix[9] = 99;
    CHECK(verify(make(r), make(h)).first_ball_difference == -1);
    // The retail run ended one frame early.
    r = h;
    r.pop_back();
    v = verify(make(r), make(h));
    CHECK(v.frames_compared == 99);
    CHECK(v.first_ball_difference == 100);
}

TEST_CASE("retail verify: LevelFinish one frame off, and the SR at LevelFinish") {
    auto h = run(200, 150), r = run(200, 151);
    bts_retail_verify v = verify(make(r, 151), make(h, 150));
    CHECK(v.finish_equal == 0);
    CHECK(v.first_ball_difference == -1);   // the ball itself agrees
    CHECK(v.sr_equal == 0);                 // each run's SR at its own LevelFinish frame: one delta apart
    CHECK(v.first_other_difference == 151); // the FINISHED flag
    CHECK(std::string(v.other_field) == "flags");

    // The SR at LevelFinish one ulp off.
    v = changed([](auto& r) { r[150].sr_ms = std::nextafter(r[150].sr_ms, INFINITY); });
    CHECK(v.sr_equal == 0);
    CHECK(v.finish_equal == 1);
    CHECK(v.first_other_difference == 151);
    CHECK(std::string(v.other_field) == "sr_ms");

    // A run that finished against one that did not.
    v = verify(make(run(200, 150), 150), make(run(200)));
    CHECK(v.finish_equal == 0);
    CHECK(v.sr_equal == 0);
}

TEST_CASE("retail verify: the camera, the contacts and frame 0's clock are not compared") {
    bts_retail_verify v = changed([](auto& r) {
        for (auto& x : r) {
            x.camera_pos[0] += 7e-4f, x.camera_dir[1] = 0.3f, x.camera_yaw = 1;
            x.contact_count = 1, x.contact_total = 2, x.contacts[0].pressure = 5, x.contacts[0].normal[2] = 1;
            x.ball_name = 0xFFFFFFFFu;
            x.flags |= BTS_TF_CAMERA | BTS_TF_AIRBORNE;
        }
    });
    CHECK(v.first_ball_difference == -1);
    CHECK(v.first_other_difference == -1);

    // IVP fields: compared only where both runs have them, frame 0's clock never.
    auto h = run(50), r = h;
    for (auto* side : {&h, &r})
        for (auto& x : *side) x.flags |= BTS_TF_IVP, x.ivp_time = 1.0 + double(x.frame) / 66;
    r[0].ivp_time = 123;  // the clock before the reset
    CHECK(verify(make(r), make(h)).first_other_difference == -1);
    r[20].ivp_pos[1] = 0.5;
    v = verify(make(r), make(h));
    CHECK(v.first_other_difference == 21);
    CHECK(std::string(v.other_field) == "ivp_pos");
    for (auto& x : r) x.flags &= uint16_t(~BTS_TF_IVP);  // the retail run fills no IVP fields: nothing to compare
    CHECK(verify(make(r), make(h)).first_other_difference == -1);
}

TEST_CASE("retail verify: the ball's contacts are compared where both runs have IVP fields") {
    auto h = run(50), r = h;
    for (auto* side : {&h, &r})
        for (auto& x : *side) {
            x.flags |= BTS_TF_IVP;
            x.contact_count = 1, x.contact_total = 1;
            x.contacts[0].kind = BTS_CONTACT_FLOOR, x.contacts[0].pressure = 2.5f, x.contacts[0].gap = 0.01f;
        }
    for (auto& x : r) {   // what retail cannot give: no observers, no level blob; and an older engine's followers
        x.contacts[0].other = 0xFFFFFFFFu, x.contacts[0].normal[1] = 1, x.contacts[0].point[2] = 4;
        x.followers = 3;
    }
    r[0].psis_this_frame = 7;   // frame 0's PSIs depend on the clock before the reset
    CHECK(verify(make(r), make(h)).first_other_difference == -1);
    auto check = [&](int64_t index, const std::function<void(bts_trace_record&)>& edit, const char* field) {
        auto x = r;
        edit(x[size_t(index)]);
        bts_retail_verify v = verify(make(x), make(h));
        CHECK(v.first_other_difference == index + 1);
        CHECK(std::string(v.other_field) == field);
    };
    check(5, [](auto& x) { x.flags |= BTS_TF_AIRBORNE; }, "airborne");
    check(6, [](auto& x) { x.contact_total = 2; }, "contact_total");
    check(7, [](auto& x) { x.contact_count = 0; }, "contact_count");
    check(8, [](auto& x) { x.contacts[0].kind = BTS_CONTACT_RAIL; }, "contact_kind");
    check(9, [](auto& x) { x.contacts[0].pressure = next_up(x.contacts[0].pressure); }, "contact_pressure");
    check(10, [](auto& x) { x.contacts[0].gap = 0; }, "contact_gap");
    check(11, [](auto& x) { x.psis_this_frame = 7; }, "psis_this_frame");
    r[12].contacts[1].pressure = 9;   // a slot beyond contact_count is not a contact
    CHECK(verify(make(r), make(h)).first_other_difference == -1);
}

TEST_CASE("retail verify: secondary fields are reported in order") {
    bts_retail_verify v = changed([](auto& r) {
        r[60].sector = 9;
        r[40].points += 10;
    });
    CHECK(v.first_ball_difference == -1);
    CHECK(v.first_other_difference == 41);
    CHECK(std::string(v.other_field) == "points");
    v = changed([](auto& r) { r[3].keys = 0; });
    CHECK(std::string(v.other_field) == "keys");
    CHECK(v.first_other_difference == 4);

    bts_retail_verify small{sizeof(uint32_t) + sizeof(int32_t)};  // an older, smaller struct: only its part is written
    auto recs = run(10);
    REQUIRE_OK(bts_retail_verify_traces(make(recs).get(), make(recs).get(), &small));
    CHECK(small.struct_size == sizeof(uint32_t) + sizeof(int32_t));
    CHECK(small.finish_equal == 1);
    bts_retail_verify bad{0};
    CHECK(bts_retail_verify_traces(make(recs).get(), make(recs).get(), &bad) == BTS_E_ARG);
}
